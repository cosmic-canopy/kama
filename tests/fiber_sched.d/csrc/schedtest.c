// The C half of tests/fiber_sched.d (KR-3 step 2): the scheduler in include/kama_sched.h, driven directly until
// `spawn fiber` lands. Each check is a numbered return; 0 is all of them. Compiled twice into one program: as it is,
// and by schedtest_poller.c with KAMA__SCHED_GENERIC, so the arm Windows and poll(2) take is tested on every host.
// Checks 15–22 drive a socket's wait (kama_os.h, KR-3 step 5) the way std's socket calls do, in a program that runs
// fibers — which defines KAMA_FIBERS before any kama header, as the emitter does for one; checks 30 and 32, a stream's
// short read. Checks 34–38 drive a File's and a child's wait (KR-7): a pipe end kama made, an inherited one, /dev/null,
// and a child's exit. Checks 40–43 drive a park straight into the next ready fiber. Checks 23–29 drive a channel's wait (kama_channel.h) and an isolate's join (kama_isolate.h), KR-3 step 6;
// both are read AFTER the scheduler here, the order no emitted program has, so linking this proves the scheduler's half
// of those seams is defined either way.
#define KAMA_FIBERS 1
#include "kama_sched.h"
#include "kama_channel.h"
#include "kama_isolate.h"
#include "schedtest.h"
#include <stdio.h>
#if !defined(_WIN32)
#include <sys/socket.h>
#include <sys/wait.h>
#endif

static int failed;
#define CHECK(n, cond) do { if (!(cond) && !failed) failed = (n); } while (0)

// The other end of a wait that a ticker must count through (24, 29, 37, 45): another thread goes once the ticker has had
// three turns, so the waiter has parked before anything can answer it, or after 5 s if no turn ever comes because the
// wait held the core, and the check then fails on its count instead of hanging. An end that came on its own timer (a
// fixed sleep, a child's start-up) raced the waiter's park instead, and once on CI it won (KR-489).
static void awaitTurns(long* turns) {
    const uint64_t until = kama_now_mono_ns() + 5000000000ull;
    while (__atomic_load_n(turns, __ATOMIC_ACQUIRE) < 3 && kama_now_mono_ns() < until) kama_sleep_ns(1000000);
}
#define TURN(t) __atomic_add_fetch(&(t), 1, __ATOMIC_RELEASE)

#if !defined(_WIN32)
// 34–37: a File's and a child's wait (kama_os.h, KR-7). A ticker counts while the waiter is parked, so a wait that
// blocked the thread would leave it at 0.
static int pp[2]; static void* pio; static int32_t pmode; static int pgot, pdone; static long pticks;
static void pipeTicker(void* a) { (void)a; while (!pdone) { kama_sched_sleep(1000000); TURN(pticks); } }
static void pipeWriter(void* a) { (void)a; kama_sched_sleep(5000000); char c = 42; (void)write(pp[1], &c, 1); }
// 34. a pipe end kama made parks as a socket does: made non-blocking and registered at its first wait; settled, it is
// blocking again, off the scheduler, and no longer kama's to switch.
static void pipeOurs(void* a) {
    (void)a; uint8_t c = 0;
    pgot = kama_file_read(pp[0], &pio, &pmode, &c, 1) == 1 ? c : -1;
    pdone = 1;
}
// 35. an inherited pipe is never switched: its read waits on a record that lasts the one wait, then reads blocking.
static void pipeInherited(void* a) {
    (void)a; uint8_t c = 0;
    pgot = kama_file_read(pp[0], &pio, &pmode, &c, 1) == 1 ? c : -1;
    pdone = 1;
}
// 36. /dev/null, which epoll and kqueue refuse to watch, is read as off a fiber: end of file at once.
static int nullEof;
static void devNull(void* a) {
    (void)a; uint8_t c; void* io = NULL; int32_t mode = 0;
    const int fd = open("/dev/null", O_RDONLY);
    nullEof = fd >= 0 && kama_file_read(fd, &io, &mode, &c, 1) == 0 && io == NULL && (mode & KAMA_FILE_STREAM);
    if (fd >= 0) close(fd);
}
// 37. a child's exit, parked on (a pidfd, EVFILT_PROC, or on the Poller arm a pause that looks again). The child reads a
// pipe to its end, and procEnder closes the pipe once the ticker has had its turns.
static int procStatus = -1, procEndWr = -1;
static void procWaiter(void* a) {
    int32_t st = 0;
    if (kama_proc_wait_parked((ptrdiff_t)(intptr_t)a, &st, NULL, NULL) > 0 && WIFEXITED(st)) procStatus = WEXITSTATUS(st);
    pdone = 1;
}
static void* procEnder(void* a) { (void)a; awaitTurns(&pticks); if (procEndWr >= 0) close(procEndWr); procEndWr = -1; return NULL; }
// 38. ...seen with a fiber always ready, as a socket's wait is (8): a turn polls only while something is registered
// (KR-264), and kqueue's wait for a child has a record of its own, which has to count. The limit makes a miss a failed
// check rather than a hang.
#define READY_LIMIT 100000000L
static long readyTurns;
static void alwaysReady(void* a) { (void)a; while (!pdone && readyTurns < READY_LIMIT) { readyTurns++; kama_sched_yield(); } }
static int pipeUp(void) {
    if (pp[0] > 0) { close(pp[0]); close(pp[1]); }
    pio = NULL; pmode = 0; pgot = 0; pticks = 0; pdone = 0;
    return pipe(pp) == 0;
}
#endif
#if defined(_WIN32)
// 37–38 on Windows (KR-3 step 8, C7): a fiber's `Process.wait()` parks on the child's process handle, through a wait
// packet into the scheduler's port, where it held the core until the child ended. 37 with a ticker that sleeps; 38 with
// a fiber always ready, so the wait's record has to count as registered for a turn to poll at all (KR-264). 37's child
// reads its stdin to the end before it exits, and winEnder closes the other end once the ticker has had its turns.
static int winStatus = -1, winDone, winEndWr = -1; static long winTicks, winTurns; static uint64_t winWaitNs;
static void winWaiter(void* a) {
    const uint64_t t0 = kama_now_mono_ns(); int32_t st = 0;
    if (kama_proc_wait_parked((ptrdiff_t)a, &st, NULL, NULL) > 0) winStatus = st;
    winWaitNs = kama_now_mono_ns() - t0; winDone = 1;
}
static void winTicker(void* a) { (void)a; while (!winDone) { TURN(winTicks); kama_sched_sleep(1000000); } }
static void* winEnder(void* a) { (void)a; awaitTurns(&winTicks); if (winEndWr >= 0) _close(winEndWr); winEndWr = -1; return NULL; }
static void winBusy(void* a) { (void)a; while (!winDone && winTurns < 100000000L) { winTurns++; kama_sched_yield(); } }
// 34–36 on Windows (KR-3 step 8, C5 and C6). 34: the parent's end of a child's pipe is an overlapped named pipe, and a
// fiber's read of it parks on the end's event (kept in `io`) while the child's end — synchronous, written here by
// another fiber after 5 ms — fills it, so the ticker counts. 341: settled (handed out), the same descriptor number is an
// anonymous pipe fed by a relay thread, which passes the next byte and then the end of file. 35: an anonymous pipe kama
// did not make is the plain call, which holds the core, so its byte is written first. 36: NUL is end of file at once.
static int32_t wpRd = -1, wpWr = -1, wpMode; static void* wpIo; static int wpGot, wpDone; static long wpTicks;
static void wpTicker(void* a) { (void)a; while (!wpDone) { TURN(wpTicks); kama_sched_sleep(1000000); } }
static void wpWriter(void* a) { (void)a; kama_sched_sleep(5000000); char c = 42; (void)_write(wpWr, &c, 1); }
static void wpReader(void* a) { (void)a; uint8_t c = 0; wpGot = kama_file_read(wpRd, &wpIo, &wpMode, &c, 1) == 1 ? c : -1; wpDone = 1; }
// 45–47 on Windows (KR-3 step 8, C4; KR-229): the zero-copy send, called directly, so a client edition — whose sendFile
// copies, since it runs two TransmitFiles at a time machine-wide — tests it too. 45: on a fiber it parks while a reader
// thread waits out the ticker's turns and then drains a 64 MiB file, and it puts the file's position back. 46: to a
// reader that never reads, with a deadline 100 ms off: TimedOut, about then, and the ticker still counted. 47: on a
// thread with no scheduler: a range running past the end of the file is cut there, and an offset past the end is 0.
#define TF_SIZE ((uint64_t)64 << 20)
static SOCKET tfOut = INVALID_SOCKET, tfIn = INVALID_SOCKET; static HANDLE tfFile = INVALID_HANDLE_VALUE;
static ptrdiff_t tfSent, tfPast; static int tfErrno; static uint64_t tfBy, tfTook; static long long tfGot;
static int tfPair(void) {                             // tfOut sends, tfIn reads, over loopback
    if (tfOut != INVALID_SOCKET) { closesocket(tfOut); closesocket(tfIn); }
    SOCKET l = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int al = sizeof a;
    if (l == INVALID_SOCKET || bind(l, (struct sockaddr*)&a, sizeof a) != 0 || listen(l, 1) != 0
        || getsockname(l, (struct sockaddr*)&a, &al) != 0) return 0;
    tfIn = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
    const int ok = connect(tfIn, (struct sockaddr*)&a, sizeof a) == 0 && (tfOut = accept(l, NULL, NULL)) != INVALID_SOCKET;
    closesocket(l);
    return ok;
}
// After the ticker's turns, read the whole file. A loaded machine may send nothing for a while, so only 30 s of silence
// ends the read early, and then the reader closes its end: the transmit fails, and check 45 says so instead of hanging.
// A reader that stopped after 500 ms of silence once left the transmit with no reader and no deadline, and 35 of 40
// copies run at once on a loaded box hung there (KR-646).
static DWORD WINAPI tfDrain(LPVOID a) {
    static char buf[1 << 16];
    (void)a;
    awaitTurns(&wpTicks);
    DWORD to = 30000; setsockopt(tfIn, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof to);
    for (int n; tfGot < (long long)TF_SIZE && (n = recv(tfIn, buf, sizeof buf, 0)) > 0;) tfGot += n;
    if (tfGot < (long long)TF_SIZE) { closesocket(tfIn); tfIn = INVALID_SOCKET; }
    return 0;
}
static void tfSender(void* a) {
    (void)a;
    const uint64_t t0 = kama_now_mono_ns();
    tfSent = kama__transmit(tfOut, tfFile, 0, TF_SIZE, tfBy ? t0 + tfBy : 0);
    tfErrno = errno; tfTook = kama_now_mono_ns() - t0; wpDone = 1;
}
static DWORD WINAPI tfThreadSends(LPVOID a) {         // 47, on a thread of its own: no scheduler here
    (void)a;
    tfSent = kama__transmit(tfOut, tfFile, TF_SIZE - 1000, 5000, 0);
    tfPast = kama__transmit(tfOut, tfFile, TF_SIZE + 10, 100, 0);
    return 0;
}
// 49 on Windows: a timer packet that never comes costs a fiber's sleep a tick, never the isolate, because the port's wait
// keeps the deadline's milliseconds beside the scheduler's high-resolution timer (Go's netpoll_windows.go does the same).
// A thread cancels the timer's packet once it is armed for a fiber's 50 ms sleep, so none comes, and the fiber still
// wakes. A scheduler that waited on the packet alone is handed one after 2 s, and the check fails on the time instead
// of hanging.
static kama__poller* lostP; static uintptr_t lostGen0; static volatile uint64_t lostTook;
static DWORD WINAPI lostThief(LPVOID a) {
    (void)a;
    const uint64_t until = kama_now_mono_ns() + 5000000000ull;
    while ((__atomic_load_n(&lostP->timerGen, __ATOMIC_ACQUIRE) == lostGen0 || !__atomic_load_n(&lostP->timerArmed, __ATOMIC_ACQUIRE))
           && kama_now_mono_ns() < until) SwitchToThread();
    (void)lostP->NtCancelWaitCompletionPacket(lostP->packet, TRUE);
    const uint64_t rescue = kama_now_mono_ns() + 2000000000ull;
    while (!lostTook && kama_now_mono_ns() < rescue) Sleep(1);
    if (!lostTook) PostQueuedCompletionStatus(lostP->port, 0, KAMA__TIMER_KEY, (LPOVERLAPPED)(void*)lostP->timerGen);
    return 0;
}
static void lostSleeper(void* a) { (void)a; const uint64_t t = kama_now_mono_ns(); kama_sched_sleep(50000000); lostTook = kama_now_mono_ns() - t; }
// `cmd /c exit 8`, its output to NUL: tens of ms to start and end. Given `in`, its stdin, `findstr` first reads that to
// its end, so the child ends when the other end is closed.
static ptrdiff_t winChild(int32_t in) {
    char* now[] = { (char*)"cmd.exe", (char*)"/c", (char*)"exit", (char*)"8", NULL };
    char* atEnd[] = { (char*)"cmd.exe", (char*)"/c", (char*)"findstr", (char*)"x", (char*)"&", (char*)"exit", (char*)"8", NULL };
    const int32_t out = kama_open_null_write();
    ptrdiff_t h = 0, job = 0; int32_t pid = 0;
    const int32_t r = kama_proc_spawn(in >= 0 ? atEnd : now, NULL, NULL, in, out, out, 0, 0, &h, &pid, &job);
    if (out >= 0) _close(out);
    winDone = 0; winStatus = -1;
    return r == 0 ? h : 0;
}
#endif

// 1. park and unpark: two fibers hand a turn back and forth. A wake reaches only a parked fiber, so each looks at the
// turn before it parks, which is the shape every waiter has.
static kama_fiber* pingF; static kama_fiber* pongF; static int pings, turn;
static void ping(void* a) {
    (void)a;
    for (int i = 0; i < 1000; i++) {
        while (turn != 0) kama_sched_park();
        pings++; turn = 1; kama_sched_unpark(pongF);
    }
}
static void pong(void* a) {
    (void)a;
    for (int i = 0; i < 1000; i++) {
        while (turn != 1) kama_sched_park();
        turn = 0; kama_sched_unpark(pingF);
    }
}

// 2. yield is round-robin.
static char order[64]; static int orderN;
static void yielder(void* a) { for (int i = 0; i < 3; i++) { order[orderN++] = (char)(intptr_t)a; kama_sched_yield(); } }

// 3. sleep: three fibers wake in deadline order, none early.
static int woke[3]; static int wokeN; static uint64_t t0; static int early;
static void sleeper(void* a) {
    const int ms = (int)(intptr_t)a;
    kama_sched_sleep((uint64_t)ms * 1000000ull);
    if (kama_now_mono_ns() - t0 < (uint64_t)ms * 1000000ull) early = 1;
    woke[wokeN++] = ms;
}

// 4. join yields the child's work.
static int childOut;
static void child(void* a) { kama_sched_sleep(1000000); childOut = (int)(intptr_t)a * 2; }
static int joined;
static void parent(void* a) { (void)a; kama_fiber* c = kama_sched_spawn(child, (void*)(intptr_t)21, 0); kama_sched_join(c); joined = childOut; }

// 40. A park goes straight to the next ready fiber only while the loop has nothing to do: a root that was woken runs next,
// ahead of a fiber already ready. And a fiber reached that way ends on the root, whichever fiber parked into it.
static kama_fiber* dRoot; static kama_fiber* dFirst; static int dSecondRan, dSecondBeforeRoot, dChainEnded;
static void dSecond(void* a) { (void)a; dSecondRan = 1; }
static void dWakesRoot(void* a) { (void)a; kama_sched_unpark(dRoot); kama_sched_park(); }
static void dLast(void* a) { (void)a; dChainEnded++; }
static void dParksInto(void* a) { (void)a; kama_sched_park(); dChainEnded++; }
// 48. ...and while a timer is set, too: a timer is checked on the loop's turns, as I/O is, and the turns still come at
// least every KAMA_SCHED_POLL_EVERY runs, so a sleep ends while two fibers park straight into each other. The limit makes
// a miss a failed check rather than a hang.
static kama_fiber* tSideA; static kama_fiber* tSideB; static volatile int tWoke; static long tTurns;
static void tSide(void* other) {
    kama_fiber** peer = (kama_fiber**)other;
    while (!tWoke && tTurns < 100000000L) { tTurns++; kama_sched_unpark(*peer); kama_sched_park(); }
    kama_sched_unpark(*peer);
}
static void tSleeper(void* a) { (void)a; kama_sched_sleep(1000000); tWoke = 1; }

#if !defined(_WIN32)
// 5. a reader parks on a socket and a writer wakes it; a writer parks on a full buffer and the reader drains it.
static int sv[2]; static kama_sched_io* rio; static kama_sched_io* wio;
static int readGot; static int readWaits;
static void reader(void* a) {
    (void)a; char buf[16];
    for (;;) {
        ssize_t n = recv(sv[0], buf, sizeof buf, 0);
        if (n > 0) { readGot = buf[0]; return; }
        if (n < 0 && errno == EAGAIN) { readWaits++; kama_sched_io_wait(rio, 1, 0); continue; }
        readGot = -1; return;
    }
}
static void writer(void* a) { (void)a; kama_sched_sleep(5000000); char c = 42; (void)send(sv[1], &c, 1, 0); }
static long filled, drained; static int writeWaits;
static void filler(void* a) {
    (void)a; static char chunk[4096]; long goal = 4l << 20;
    while (filled < goal) {
        size_t want = goal - filled < (long)sizeof chunk ? (size_t)(goal - filled) : sizeof chunk;
        ssize_t n = send(sv[1], chunk, want, 0);
        if (n > 0) { filled += n; continue; }
        if (errno == EAGAIN) { writeWaits++; kama_sched_io_wait(wio, 2, 0); continue; }
        return;
    }
    shutdown(sv[1], SHUT_WR);
}
static void drainer(void* a) {
    (void)a; static char buf[65536];
    for (;;) {
        ssize_t n = recv(sv[0], buf, sizeof buf, 0);
        if (n > 0) { drained += n; continue; }
        if (n == 0) return;
        if (errno == EAGAIN) { kama_sched_io_wait(rio, 1, 0); continue; }
        return;
    }
}
// 6. a read with a deadline and no data times out, not early.
static int timedOut; static int tooEarly;
static void deadliner(void* a) {
    (void)a; char c;
    const uint64_t start = kama_now_mono_ns(), deadline = start + 20000000ull;
    for (;;) {
        if (recv(sv[0], &c, 1, 0) > 0) return;
        if (!kama_sched_io_wait(rio, 1, deadline)) { timedOut = 1; tooEarly = kama_now_mono_ns() < deadline; return; }
    }
}
// 7. a remote wake from another thread ends a park with no deadline.
static kama_fiber* waitingF; static volatile int remoteDone; static int remoteSeen;
static void* remoteThread(void* a) {
    (void)a;
    while (!__atomic_load_n(&waitingF, __ATOMIC_ACQUIRE)) { }
    kama_sleep_ns(10000000);
    __atomic_store_n(&remoteDone, 1, __ATOMIC_RELEASE);
    kama_sched_wake(waitingF);
    return NULL;
}
static void remoteWaiter(void* a) {
    (void)a;
    __atomic_store_n(&waitingF, kama_fiber_current(), __ATOMIC_RELEASE);
    while (!__atomic_load_n(&remoteDone, __ATOMIC_ACQUIRE)) kama_sched_park();
    remoteSeen = 1;
}
// 8. I/O is polled every KAMA_SCHED_POLL_EVERY runs, even with a fiber always ready.
static volatile int readerRan; static long spins;
static void busy(void* a) { (void)a; while (!readerRan && spins < 1000000) { spins++; kama_sched_yield(); } }
static void starved(void* a) { (void)a; char c; while (recv(sv[0], &c, 1, 0) <= 0) kama_sched_io_wait(rio, 1, 0); readerRan = 1; }
static void* lateWriter(void* a) { (void)a; kama_sleep_ns(5000000); char c = 7; (void)send(sv[1], &c, 1, 0); return NULL; }
// 43. ...and so with fibers that park straight into each other, one always ready, and no visit to the loop of their own:
// the poll still comes round. The limit makes a miss a failed check rather than a hang.
static kama_fiber* cSideA; static kama_fiber* cSideB; static volatile int cRead; static long cTurns;
static void cSide(void* other) {
    kama_fiber** peer = (kama_fiber**)other;
    while (!cRead && cTurns < 100000000L) { cTurns++; kama_sched_unpark(*peer); kama_sched_park(); }
    kama_sched_unpark(*peer);
}
static void cReader(void* a) { (void)a; char c; while (recv(sv[0], &c, 1, 0) <= 0) kama_sched_io_wait(rio, 1, 0); cRead = 1; }

// 15–22: a socket's wait, as std's calls run it — kama_net_ready before the call, kama_net_retry after it fails.
static int np[2];                                    // a fresh blocking pair per check
static void* nio; static int32_t nmode; static int nread, nwaits;
static int pairUp(void) {
    if (np[0] > 0) { kama_net_close(np[0], NULL); kama_net_close(np[1], NULL); }
    nio = NULL; nmode = 0; nread = 0; nwaits = 0;
    return socketpair(AF_UNIX, SOCK_STREAM, 0, np) == 0;
}
static int nonBlocking(int fd) { return (fcntl(fd, F_GETFL) & O_NONBLOCK) != 0; }
// The socket a scheduler holds, asked without changing it: epoll's MOD and kqueue's delete both say ENOENT for one
// it does not.
static int heldBy(kama_sched* s, int fd) {
#if defined(KAMA__SCHED_EPOLL)
    if (kama__sched_ring(s)) return 0;               // the ring arm registers nothing with the OS (KR-253: every wait is a submission)
    struct epoll_event ev; memset(&ev, 0, sizeof ev); ev.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET;
    return !(epoll_ctl(((kama__poller*)s->poller)->epfd, EPOLL_CTL_MOD, fd, &ev) != 0 && errno == ENOENT);
#elif defined(KAMA__SCHED_KQUEUE)
    struct kevent d, r; EV_SET(&d, (uintptr_t)fd, EVFILT_READ, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    return !(kevent(((kama__poller*)s->poller)->kq, &d, 1, &r, 1, NULL) == 1 && (r.flags & EV_ERROR) && r.data == ENOENT);
#else
    (void)s; (void)fd; return 0;                     // the Poller arm holds a socket only while a fiber waits on it
#endif
}
// 15. a read on a fiber: the socket is made non-blocking as kama's own and registered, the read parks, and a write
// from another fiber wakes it.
static void netReader(void* a) {
    (void)a; char c;
    if (kama_net_ready(np[0], &nio, &nmode, 0) != 0) { nread = -1; return; }
    for (;;) {
        ssize_t n = recv(np[0], &c, 1, KAMA__NET_DONTWAIT(nmode));
        if (n > 0) { nread = c; return; }
        nwaits++;
        if (!kama_net_retry(np[0], nio, nmode, 1, 0)) { nread = -2; return; }
    }
}
static void netWriter(void* a) { (void)a; kama_sched_sleep(3000000); char c = 42; (void)send(np[1], &c, 1, 0); }
// 16. a socket the program made non-blocking answers WouldBlock on a fiber: it is not registered and never waits.
static int wouldBlock, unregistered;
static void netProgramNb(void* a) {
    (void)a; char c;
    if (kama_net_set_mode(np[0], nio, &nmode, 1) != 0) return;
    if (kama_net_ready(np[0], &nio, &nmode, 0) != 0) return;
    unregistered = nio == NULL;
    if (recv(np[0], &c, 1, KAMA__NET_DONTWAIT(nmode)) < 0 && !kama_net_retry(np[0], nio, nmode, 1, 0)) wouldBlock = errno == EAGAIN;
}
// 17. a read deadline on a fiber times out, not early; one already passed fails the call before it is made.
static int netTimedOut, netEarly, netExpired;
static void netDeadline(void* a) {
    (void)a; char c;
    const uint64_t by = kama_now_mono_ns() + 20000000ull;
    if (kama_net_ready(np[0], &nio, &nmode, by) != 0) return;
    for (;;) {
        if (recv(np[0], &c, 1, KAMA__NET_DONTWAIT(nmode)) > 0) return;
        if (!kama_net_retry(np[0], nio, nmode, 1, by)) { netTimedOut = errno == ETIMEDOUT; netEarly = kama_now_mono_ns() < by; break; }
    }
    netExpired = kama_net_ready(np[0], &nio, &nmode, by) == -1 && errno == ETIMEDOUT;
}
// 18. on a thread, which runs no scheduler: a deadline waits in poll(2) and times out; a byte before it is read; and
// with no deadline the socket is blocking again, as before fibers.
static int thTimedOut, thEarly, thGot, thBlocking;
static void* netThread(void* a) {
    (void)a; char c; void* io = NULL; int32_t mode = KAMA_NET_DEADLINE;
    uint64_t by = kama_now_mono_ns() + 20000000ull;
    if (kama_net_ready(np[0], &io, &mode, by) != 0 || io || !(mode & KAMA_NET_KAMA_NB)) return NULL;
    for (;;) {
        if (recv(np[0], &c, 1, 0) > 0) return NULL;
        if (!kama_net_retry(np[0], io, mode, 1, by)) { thTimedOut = errno == ETIMEDOUT; thEarly = kama_now_mono_ns() < by; break; }
    }
    by = kama_now_mono_ns() + 2000000000ull;
    c = 9; (void)send(np[1], &c, 1, 0);
    for (;;) {
        if (recv(np[0], &c, 1, 0) > 0) { thGot = c; break; }
        if (!kama_net_retry(np[0], io, mode, 1, by)) break;
    }
    mode &= ~KAMA_NET_DEADLINE;
    thBlocking = kama_net_ready(np[0], &io, &mode, 0) == 0 && mode == 0 && !nonBlocking(np[0]);
    return NULL;
}
// 19. a socket registered here and then used on another isolate: that isolate takes it off this queue itself and
// hands the record back, which the next turn here frees.
static int relHeld, relBlocking;
static void* netElsewhere(void* a) {
    (void)a;
    relBlocking = kama_net_ready(np[0], &nio, &nmode, 0) == 0 && !nio && nmode == 0 && !nonBlocking(np[0]);
    return NULL;
}
static void noop(void* a) { (void)a; }
// 20. a registration whose scheduler has ended: the releaser frees it, and the scheduler with it.
static void* goneIo; static int32_t goneRefs;
static void* goneHome(void* a) {
    (void)a; int32_t mode = 0;
    kama_sched* s = kama_sched_current();                // this thread runs a scheduler, and registers on it
    if (kama_net_ready(np[1], &goneIo, &mode, 0) != 0) return NULL;
    kama_sched_destroy();                                // it ends; the registration still holds it
    goneRefs = __atomic_load_n(&s->refs, __ATOMIC_ACQUIRE);
    return NULL;
}
// 21. kqueue queues no change that outlives its wait: none after registering, none after a write wait that timed out
// before any wait applied it.
static int noChanges;
static void netWriteTimeout(void* a) {
    (void)a;
    kama_sched* s = (kama_sched*)kama__fibers.sched;
    if (kama_net_ready(np[1], &nio, &nmode, 0) != 0) return;
#if defined(KAMA__SCHED_KQUEUE)
    const int fresh = s->nChanges == 0;
    (void)kama_sched_io_wait((kama_sched_io*)nio, 2, kama_now_mono_ns() + 1);
    noChanges = fresh && s->nChanges == 0;
#else
    (void)s; noChanges = 1;
#endif
}
// 22. a connect on a fiber resolves as a blocking one would: to a listener, connected; to a closed port, refused.
static int conOk, conRefused;
static void netConnect(void* a) {
    struct sockaddr_in* to = (struct sockaddr_in*)a;
    for (int pass = 0; pass < 2; pass++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0); void* io = NULL; int32_t mode = 0;
        if (fd < 0 || kama_net_ready(fd, &io, &mode, 0) != 0) return;
        int rc = connect(fd, (struct sockaddr*)&to[pass], sizeof to[pass]);
        if (rc != 0) rc = kama_net_connected(fd, io, mode, kama_now_mono_ns() + 2000000000ull);
        if (pass == 0) conOk = rc == 0;
        else conRefused = rc != 0 && errno == ECONNREFUSED;
        kama_net_close(fd, io);
    }
}
// 30. a stream read that came back short (KR-251): on an edge backend the next read parks first, so it never meets
// EAGAIN (the Poller arm learns nothing from a short read, and meets it once); a byte that arrives after the short read
// and before that park still wakes it; the park keeps the read's deadline; and a socket the program made non-blocking
// answers WouldBlock instead of parking.
#if defined(KAMA__SCHED_POLLER)
enum { EDGE = 0 };
#else
enum { EDGE = 1 };
#endif
static int shortFirst, shortAgain, shortEagains, shortLate, shortTimedOut, shortNb;
static ssize_t shortRead(char* buf) {   // one read of up to 8 bytes, recorded as std's stream read records it
    ssize_t n = recv(np[0], buf, 8, KAMA__NET_DONTWAIT(nmode));
    if (n > 0) kama_net_short(nio, 1, n, 8);
    return n;
}
static void netShortReader(void* a) {
    (void)a; char buf[8];
    if (kama_net_ready(np[0], &nio, &nmode, 0) != 0) return;
    shortFirst = shortRead(buf) == 1;                          // the driver's one byte, of eight asked
    if (kama_net_drained(nio, nmode, 1, 0) != 0) return;       // parks: the writer's byte wakes it
    for (;;) {
        if (shortRead(buf) > 0) { shortAgain = buf[0] == 'b'; break; }
        shortEagains++;
        if (!kama_net_retry(np[0], nio, nmode, 1, 0)) return;
    }
    (void)send(np[1], "c", 1, 0);                              // arrives while this fiber runs: no poll has seen it
    if (kama_net_drained(nio, nmode, 1, kama_now_mono_ns() + 2000000000ull) != 0) return;
    shortLate = shortRead(buf) == 1 && buf[0] == 'c';
    const uint64_t by = kama_now_mono_ns() + 20000000ull;      // nothing more comes
    const int32_t rc = kama_net_drained(nio, nmode, 1, by);
    shortTimedOut = EDGE ? rc == -1 && errno == ETIMEDOUT && kama_now_mono_ns() >= by : rc == 0;
    kama_net_short(nio, 1, 1, 8);
    if (kama_net_set_mode(np[0], nio, &nmode, 1) != 0) return;
    shortNb = kama_net_drained(nio, nmode, 1, 0) == 0 && recv(np[0], buf, 8, KAMA__NET_DONTWAIT(nmode)) < 0
           && !kama_net_retry(np[0], nio, nmode, 1, 0) && errno == EAGAIN;
}
static void netShortWriter(void* a) { (void)a; (void)send(np[1], "b", 1, 0); }
// 32. a short read from a peer that had already closed: an edge-triggered queue reports the close once, with the last
// data, so the read after it must meet the end rather than park for an edge that will never come (the hang TSan's
// timing found in fiber_tcp_bulk; tokio keeps its closed bits for the same reason).
static int eofShort, eofSeen;
static void netShortEof(void* a) {
    (void)a; char buf[8];
    if (kama_net_ready(np[0], &nio, &nmode, 0) != 0) return;
    kama_sched_sleep(1000000);                                 // a poll runs: it reports the byte and the close at once
    eofShort = shortRead(buf) == 1;
    if (kama_net_drained(nio, nmode, 1, kama_now_mono_ns() + 2000000000ull) != 0) return;   // the hang: 2 s, then fails
    eofSeen = recv(np[0], buf, 8, KAMA__NET_DONTWAIT(nmode)) == 0;
}
#endif

// 9. ten thousand fibers, each sleeping a moment, all end and are freed.
static int many;
static void brief(void* a) { kama_sched_sleep((uint64_t)((intptr_t)a % 7) * 100000ull); many++; }

// 281. two stacks made one after the other start at different lines of their pages, and inside their own stacks
// (KR-254's colour), with at least the stack they asked for below.
#if !defined(KAMA_FIBER_WIN)
static void idleFiber(void* a) { (void)a; }
#endif

// 11–14. the root parks: a join, a `scope`'s wait (on the root and on a fiber), a timed sleep, each running the loop
// inside the park until it is woken (decision 1).
static int scoped, inner, nested;
static void counted(void* a) { kama_sched_sleep((uint64_t)((intptr_t)a % 5) * 100000ull); scoped++; }
static void leaf(void* a) { (void)a; kama_sched_yield(); inner++; }
static void nest(void* a) {
    (void)a;
    kama_fiber_scope in = { 0, 0 };
    for (int i = 0; i < 3; i++) kama_sched_scopeSpawn(&in, leaf, 0, 0);
    kama_sched_scopeWait(&in);
    nested = inner == 3 && !in.head;
}

// 23–28: a channel's wait on a fiber, through the calls std's Sender and Receiver make. A channel of ints with one sender
// and one receiver claimed, as `Channel.sender()` and `.receiver()` leave one, and its end: the factory and whatever
// endpoints are left let go, the last of them freeing the queue.
static void* chanOf(size_t cap) {
    void* ch = kama_channel_new(sizeof(int), cap);
    kama_channel_add_sender(ch); kama_channel_add_receiver(ch);
    return ch;
}
static void chanEnd(void* ch, int senders, int receivers) {
    int last = kama_channel_close_factory(ch);
    while (senders-- > 0) last = kama_channel_close_sender(ch);
    while (receivers-- > 0) last = kama_channel_close_receiver(ch);
    if (last) { int v; while (kama_channel_try_pop(ch, &v)) { } kama_channel_free((kama_channel_t*)ch); }
}
// 23. two fibers on one isolate over two rendezvous channels: every receive and every send parks, and the other runs.
static void* chA; static void* chB; static int pingSum, pongN;
static void chanPing(void* a) {
    (void)a;
    for (int i = 1; i <= 1000; i++) {
        int r = 0;
        if (kama_channel_send(chA, &i) != 0 || kama_channel_recv(chB, &r) != 0 || r != i + 1) break;
        pingSum += r;
    }
    (void)kama_channel_close_sender(chA);                     // the answerer hears the close and ends
}
static void chanPong(void* a) {
    (void)a;
    int v;
    while (kama_channel_recv(chA, &v) == 0) { v++; if (kama_channel_send(chB, &v) != 0) return; pongN++; }
}
// 24. a send from another thread wakes a fiber parked in a receive, and the isolate's other fiber runs meanwhile.
static void* chR; static int remoteGot; static long chanTicks;
static void* chanRemoteSender(void* a) { (void)a; awaitTurns(&chanTicks); int v = 24; (void)kama_channel_send(chR, &v); return NULL; }
static void chanRemoteWaiter(void* a) { (void)a; int v = 0; if (kama_channel_recv(chR, &v) == 0) remoteGot = v; }
static void chanTicker(void* a) { (void)a; while (!remoteGot && chanTicks < 100000000) { TURN(chanTicks); kama_sched_yield(); } }
// 25. a full ring parks its sender until the receiver, a fiber on the same isolate, takes one.
static void* chF; static int fedSum, fedInOrder = 1;
static void chanFeeder(void* a) {
    (void)a;
    for (int i = 1; i <= 100; i++) if (kama_channel_send(chF, &i) != 0) return;
    (void)kama_channel_close_sender(chF);
}
static void chanEater(void* a) {
    (void)a;
    int v, want = 1;
    while (kama_channel_recv(chF, &v) == 0) { if (v != want++) fedInOrder = 0; fedSum += v; kama_sched_yield(); }
}
// Fiber sleeps are judged one by one (checks 26 and 44), never by their total: a timer that rounds up to Windows' ~15.6 ms
// tick makes every sleep tick-long, while a shared CI runner that stalls the process makes a few long (CI #467 failed
// check 44's old total, CI #510 check 26's, each with the runtime correct). So the `n` sleeps of `asked` ns hold when
// at most half reach 10 ms and none returns early; when they do not, they are printed to stderr, which the harness
// shows under a FAIL.
static int spansHold(const uint64_t* s, int n, uint64_t asked, int check) {
    int slow = 0, early = 0;
    for (int i = 0; i < n; i++) { slow += s[i] >= 10000000; early += s[i] < asked; }
    if (2 * slow <= n && !early) return 1;
    fprintf(stderr, "check %d: %d sleeps of %llu us took (us):", check, n, (unsigned long long)(asked / 1000));
    for (int i = 0; i < n; i++) fprintf(stderr, " %llu", (unsigned long long)(s[i] / 1000));
    fprintf(stderr, "\n");
    return 0;
}
// ...and a set that does not hold is measured again by `round`, up to five sets in all, as Go's own time tests do on a
// slow builder (time/sleep_test.go, TestAfterQueuing). A loaded machine slows a thread's own timer as much as a fiber's
// (KR-646: with 20 busy threads on 20 cores, 30% of either's 1 ms sleeps took 10 ms or more, CI #642's profile), so one
// set proves little; a timer that falls back to the tick fails every set, and a stall passes once it lifts.
static int spansHoldAgain(void (*round)(void), const uint64_t* s, const int* n, uint64_t asked, int check) {
    for (int set = 0; set < 5; set++) {
        if (set) round();
        if (spansHold(s, *n, asked, check)) return 1;
    }
    return 0;
}
// 26. a timed receive parks with a deadline: it times out no earlier than asked, then receives what a sibling sends late,
// and a third fiber runs while it waits. That fiber is spawned last and the ready queue is FIFO, so a receive that held
// the thread would time out before the ticker ever ran: it has ticked by then. Its 1 ms sleeps are about 1 ms everywhere,
// Windows too since KR-3 step 8 (the scheduler's high-resolution timer, where they were the ~15.6 ms tick), judged as
// above.
static void* chT; static int timedOutOk, timedGot, timedTicks, timedTicksAtTimeout, timedSpans;
static uint64_t timedSpan[256];
static void chanTimed(void* a) {
    (void)a;
    int v = 0;
    const uint64_t t = kama_now_mono_ns();
    int r = kama_channel_recv_timeout(chT, &v, 20000000);
    timedOutOk = r == 1 && kama_now_mono_ns() - t >= 20000000;
    timedTicksAtTimeout = timedTicks;
    r = kama_channel_recv_timeout(chT, &v, 5000000000LL);
    if (r == 0) timedGot = v;
}
static void chanLate(void* a) { (void)a; kama_sched_sleep(100000000); int v = 26; (void)kama_channel_send(chT, &v); }
static void chanTimedTicker(void* a) {
    (void)a;
    while (!timedGot) {
        timedTicks++;
        const uint64_t t = kama_now_mono_ns();
        kama_sched_sleep(1000000);
        if (timedSpans < 256) timedSpan[timedSpans++] = kama_now_mono_ns() - t;
    }
}
static void timedRound(void) {                        // one run of 26, from fresh counts
    timedOutOk = timedGot = timedTicks = timedTicksAtTimeout = timedSpans = 0;
    chT = chanOf(1);
    kama_sched_detach(kama_sched_spawn(chanTimed, 0, 0));
    kama_sched_detach(kama_sched_spawn(chanLate, 0, 0));
    kama_sched_detach(kama_sched_spawn(chanTimedTicker, 0, 0));
    kama_sched_run();
    chanEnd(chT, 1, 1);
}
// 27. the last sender's close wakes every fiber parked in a receive.
static void* chC; static int closedSeen;
static void chanClosedWaiter(void* a) { (void)a; int v; if (kama_channel_recv(chC, &v) == -1) closedSeen++; }
static void chanCloser(void* a) { (void)a; kama_sched_sleep(5000000); (void)kama_channel_close_sender(chC); }
// 28. a receive on another thread wakes a fiber parked in a send on a full ring, and the last receiver's close wakes it
// for good: its send answers -1.
static void* chS; static int stuffed, undelivered;
static void* chanSlowEater(void* a) {
    (void)a;
    int v;
    for (int i = 0; i < 3; i++) { kama_sleep_ns(5000000); (void)kama_channel_recv(chS, &v); }
    kama_sleep_ns(5000000);
    (void)kama_channel_close_receiver(chS);
    return NULL;
}
static void chanStuffer(void* a) {
    (void)a;
    for (int i = 0; i < 10; i++) { if (kama_channel_send(chS, &i) != 0) { undelivered = 1; return; } stuffed++; }
}
// 29. a fiber's join of an isolate parks it until the isolate's thread has ended, and the core runs a sibling meanwhile:
// the ticker is spawned after the joiner, and the isolate ends only after the ticker's turns.
static int isoRan, isoJoined; static long isoTicks;
static void* isoChild(void* a) { (void)a; awaitTurns(&isoTicks); isoRan = 1; return NULL; }
static void isoJoiner(void* a) { kama_isolate_join((kama_isolate_t)a); isoJoined = isoRan; }
static void isoTicker(void* a) { (void)a; while (!isoJoined) { TURN(isoTicks); kama_sched_sleep(1000000); } }
// 44. a short sleep is short: a sleep of 100 µs takes far less than Windows' ~15.6 ms tick, which is what a fiber's sleep
// was there until KR-3 step 8 gave each scheduler a high-resolution timer (C2). Ten, judged one by one as 26's are (idle
// here the ten take ~5 ms).
static uint64_t shortSpan[10];
static void shortSleeper(void* a) {
    (void)a;
    for (int i = 0; i < 10; i++) {
        const uint64_t t = kama_now_mono_ns();
        kama_sched_sleep(100000);
        shortSpan[i] = kama_now_mono_ns() - t;
    }
}
static const int shortN = 10;
static void shortRound(void) { kama_sched_detach(kama_sched_spawn(shortSleeper, 0, 0)); kama_sched_run(); }

int fiber_sched_selftest(void) {
    kama_sched_current();
    pingF = kama_sched_spawn(ping, 0, 0); pongF = kama_sched_spawn(pong, 0, 0);
    kama_sched_detach(pingF); kama_sched_detach(pongF);
    kama_sched_run();
    CHECK(1, pings == 1000);

    for (int i = 0; i < 3; i++) kama_sched_detach(kama_sched_spawn(yielder, (void*)(intptr_t)('a' + i), 0));
    kama_sched_run();
    CHECK(2, orderN == 9 && memcmp(order, "abcabcabc", 9) == 0);

    t0 = kama_now_mono_ns();
    kama_sched_detach(kama_sched_spawn(sleeper, (void*)(intptr_t)30, 0));
    kama_sched_detach(kama_sched_spawn(sleeper, (void*)(intptr_t)10, 0));
    kama_sched_detach(kama_sched_spawn(sleeper, (void*)(intptr_t)20, 0));
    kama_sched_run();
    CHECK(3, wokeN == 3 && woke[0] == 10 && woke[1] == 20 && woke[2] == 30 && !early);

    kama_sched_detach(kama_sched_spawn(parent, 0, 0));
    kama_sched_run();
    CHECK(4, joined == 42);

#if defined(_WIN32)
    {
        int ends[2] = { -1, -1 };
        CHECK(371, _pipe(ends, 64, _O_BINARY | _O_NOINHERIT) == 0);
        winEndWr = ends[1]; winTicks = 0;
        const ptrdiff_t kid = winChild(ends[0]);
        if (ends[0] >= 0) _close(ends[0]);
        CHECK(370, kid != 0);
        kama_isolate_t ender = kama_isolate_spawn(winEnder, NULL, 0);
        kama_sched_detach(kama_sched_spawn(winWaiter, (void*)kid, 0));
        kama_sched_detach(kama_sched_spawn(winTicker, 0, 0));
        kama_sched_run();
        kama_isolate_join(ender);
        CHECK(37, winStatus == 8 && winTicks >= 3);
        // A wait of 5 s with no ticks is one that held the core until the ender gave up on the ticker (measured with a
        // blocking wait put in: `status 8, 0 ticks over a 5006.28 ms wait`).
        if (!(winStatus == 8 && winTicks >= 3))
            fprintf(stderr, "check 37: status %d, %ld ticks over a %.2f ms wait\n", winStatus, winTicks, (double)winWaitNs / 1e6);
        const ptrdiff_t kid2 = winChild(-1);
        CHECK(380, kid2 != 0);
        kama_sched_detach(kama_sched_spawn(winWaiter, (void*)kid2, 0));
        kama_sched_detach(kama_sched_spawn(winBusy, 0, 0));
        kama_sched_run();
        CHECK(38, winStatus == 8 && winTurns < 100000000L && kama_sched_current()->ios == 0);
    }
    {
        CHECK(340, kama_pipe(0, &wpRd, &wpWr) == 0);
        wpMode = KAMA_FILE_OURS; wpIo = NULL; wpGot = 0; wpDone = 0; wpTicks = 0;
        kama_sched_detach(kama_sched_spawn(wpReader, 0, 0));
        kama_sched_detach(kama_sched_spawn(wpWriter, 0, 0));
        kama_sched_detach(kama_sched_spawn(wpTicker, 0, 0));
        kama_sched_run();
        CHECK(34, wpGot == 42 && wpTicks >= 2 && wpIo && kama_sched_current()->ios == 0);
        kama_file_settle(wpRd, &wpIo, &wpMode);
        char c = 43; uint8_t got = 0;
        const int relayed = _write(wpWr, &c, 1) == 1 && _read(wpRd, &got, 1) == 1 && got == 43;
        _close(wpWr);
        const int ended = _read(wpRd, &got, 1) == 0;                  // the relay saw the child's end close
        CHECK(341, relayed && ended && !wpIo && !(wpMode & (KAMA_FILE_OURS | KAMA_FILE_WRITES)));
        _close(wpRd);

        int ap[2];
        CHECK(350, _pipe(ap, 4096, _O_BINARY) == 0);
        c = 42; (void)_write(ap[1], &c, 1);
        wpRd = ap[0]; wpMode = 0; wpIo = NULL; wpGot = 0; wpDone = 0;
        kama_sched_detach(kama_sched_spawn(wpReader, 0, 0));
        kama_sched_run();
        CHECK(35, wpGot == 42 && !wpIo && wpMode == 0);
        _close(ap[0]); _close(ap[1]);

        const int nul = _open("NUL", _O_RDONLY | _O_BINARY);
        void* io = NULL; int32_t mode = 0;
        CHECK(36, nul >= 0 && kama_file_read(nul, &io, &mode, &got, 1) == 0 && !io);
        if (nul >= 0) _close(nul);
    }
    {
        wchar_t dir[MAX_PATH], path[MAX_PATH];
        GetTempPathW(MAX_PATH, dir);
        CHECK(450, kama_net_init() == 0 && GetTempFileNameW(dir, L"kst", 0, path) != 0);
        HANDLE w = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
        static uint8_t chunk[1 << 16];
        for (size_t i = 0; i < sizeof chunk; i++) chunk[i] = (uint8_t)(i * 31 + 7);
        for (uint64_t put = 0; w != INVALID_HANDLE_VALUE && put < TF_SIZE; put += sizeof chunk) { DWORD d; WriteFile(w, chunk, sizeof chunk, &d, NULL); }
        if (w != INVALID_HANDLE_VALUE) CloseHandle(w);
        tfFile = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, NULL);
        CHECK(451, tfFile != INVALID_HANDLE_VALUE && tfPair());
        LARGE_INTEGER at, pos; at.QuadPart = 12345; SetFilePointerEx(tfFile, at, NULL, FILE_BEGIN);

        tfBy = 0; tfGot = 0; wpDone = 0; wpTicks = 0;
        HANDLE drain = CreateThread(NULL, 0, tfDrain, NULL, 0, NULL);
        kama_sched_detach(kama_sched_spawn(tfSender, 0, 0));
        kama_sched_detach(kama_sched_spawn(wpTicker, 0, 0));
        kama_sched_run();
        WaitForSingleObject(drain, INFINITE); CloseHandle(drain);
        at.QuadPart = 0; SetFilePointerEx(tfFile, at, &pos, FILE_CURRENT);
        CHECK(45, tfSent == (ptrdiff_t)TF_SIZE && tfGot == (long long)TF_SIZE && wpTicks >= 3 && pos.QuadPart == 12345
                  && kama_sched_current()->ios == 0);

        CHECK(460, tfPair());
        tfBy = 100000000; wpDone = 0; wpTicks = 0;
        kama_sched_detach(kama_sched_spawn(tfSender, 0, 0));
        kama_sched_detach(kama_sched_spawn(wpTicker, 0, 0));
        kama_sched_run();
        CHECK(46, tfSent == -1 && tfErrno == ETIMEDOUT && tfTook >= 100000000 && tfTook < 2000000000 && wpTicks >= 3
                  && kama_sched_current()->ios == 0);

        CHECK(470, tfPair());
        HANDLE t = CreateThread(NULL, 0, tfThreadSends, NULL, 0, NULL);
        WaitForSingleObject(t, INFINITE); CloseHandle(t);
        CHECK(47, tfSent == 1000 && tfPast == 0);
        closesocket(tfOut); closesocket(tfIn); CloseHandle(tfFile);
    }
    {
        lostP = (kama__poller*)kama_sched_current()->poller; lostGen0 = lostP->timerGen; lostTook = 0;
        HANDLE t = CreateThread(NULL, 0, lostThief, NULL, 0, NULL);
        kama_sched_detach(kama_sched_spawn(lostSleeper, 0, 0));
        kama_sched_run();
        WaitForSingleObject(t, INFINITE); CloseHandle(t);
        CHECK(49, lostTook >= 50000000 && lostTook < 1000000000);
    }
#endif

#if !defined(_WIN32)
    CHECK(50, socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    for (int i = 0; i < 2; i++) { int fl = fcntl(sv[i], F_GETFL); fcntl(sv[i], F_SETFL, fl | O_NONBLOCK); }
    rio = kama_sched_io_open(sv[0]); wio = kama_sched_io_open(sv[1]);
    CHECK(51, rio && wio);
    kama_sched_detach(kama_sched_spawn(reader, 0, 0));
    kama_sched_detach(kama_sched_spawn(writer, 0, 0));
    kama_sched_run();
    CHECK(5, readGot == 42 && readWaits >= 1);

    kama_sched_detach(kama_sched_spawn(deadliner, 0, 0));
    kama_sched_run();
    CHECK(6, timedOut && !tooEarly);

    pthread_t th;
    CHECK(70, pthread_create(&th, NULL, remoteThread, NULL) == 0);
    kama_sched_detach(kama_sched_spawn(remoteWaiter, 0, 0));
    kama_sched_run();
    pthread_join(th, NULL);
    CHECK(7, remoteSeen);

    pthread_t lw;
    CHECK(80, pthread_create(&lw, NULL, lateWriter, NULL) == 0);
    kama_sched_detach(kama_sched_spawn(starved, 0, 0));
    kama_sched_detach(kama_sched_spawn(busy, 0, 0));
    kama_sched_run();
    pthread_join(lw, NULL);
    CHECK(8, readerRan && spins < 1000000);

    { char junk[64]; while (recv(sv[0], junk, sizeof junk, 0) > 0) { } }   // what the checks above left unread
    {
        CHECK(430, pthread_create(&lw, NULL, lateWriter, NULL) == 0);
        kama_fiber* cr = kama_sched_spawn(cReader, 0, 0);
        cSideA = kama_sched_spawn(cSide, &cSideB, 0);
        cSideB = kama_sched_spawn(cSide, &cSideA, 0);
        kama_sched_join(cr);                                  // the root parks, so the sides may park into each other
        kama_sched_detach(cSideA); kama_sched_detach(cSideB);
        kama_sched_run();
        pthread_join(lw, NULL);
        CHECK(43, cRead && cTurns < 100000000L);
    }
    { char junk[64]; while (recv(sv[0], junk, sizeof junk, 0) > 0) { } }
    kama_sched_detach(kama_sched_spawn(filler, 0, 0));
    kama_sched_detach(kama_sched_spawn(drainer, 0, 0));
    kama_sched_run();
    CHECK(10, filled == 4l << 20 && drained == filled && writeWaits >= 1);
    kama_sched_io_close(rio); kama_sched_io_close(wio);
    close(sv[0]); close(sv[1]);

    kama_sched* self = kama_sched_current();
    const int32_t baseRefs = self->refs;
    CHECK(150, pairUp());
    kama_sched_detach(kama_sched_spawn(netReader, 0, 0));
    kama_sched_detach(kama_sched_spawn(netWriter, 0, 0));
    kama_sched_run();
    CHECK(15, nread == 42 && nwaits >= 1 && nio && nmode == KAMA_NET_KAMA_NB && nonBlocking(np[0]) && self->refs == baseRefs + 1);
    kama_net_release(nio); nio = NULL;
    CHECK(151, self->refs == baseRefs && !heldBy(self, np[0]));

    CHECK(160, pairUp());
    kama_sched_detach(kama_sched_spawn(netProgramNb, 0, 0));
    kama_sched_run();
    CHECK(16, wouldBlock && unregistered && nmode == KAMA_NET_PROGRAM_NB);

    CHECK(170, pairUp());
    kama_sched_detach(kama_sched_spawn(netDeadline, 0, 0));
    kama_sched_run();
    CHECK(17, netTimedOut && !netEarly && netExpired);
    kama_net_release(nio); nio = NULL;

    CHECK(180, pairUp());
    pthread_t nt;
    CHECK(181, pthread_create(&nt, NULL, netThread, NULL) == 0);
    pthread_join(nt, NULL);
    CHECK(18, thTimedOut && !thEarly && thGot == 9 && thBlocking);

    CHECK(190, pairUp());
    CHECK(191, kama_net_ready(np[0], &nio, &nmode, 0) == 0 && nio);   // on the root: registered here
#if !defined(KAMA__SCHED_POLLER)
    if (!kama__sched_ring(self)) CHECK(192, heldBy(self, np[0]));   // an arm that registers with the OS: it did
#endif
    pthread_t el;
    CHECK(193, pthread_create(&el, NULL, netElsewhere, NULL) == 0);
    pthread_join(el, NULL);
    relHeld = heldBy(self, np[0]);
    const int handedBack = __atomic_load_n(&self->freed, __ATOMIC_ACQUIRE) != NULL;
    kama_sched_detach(kama_sched_spawn(noop, 0, 0));
    kama_sched_run();                                        // the next turn frees what was handed back
    CHECK(19, relBlocking && !relHeld && handedBack && !self->freed && self->refs == baseRefs);

    CHECK(200, pairUp());
    pthread_t gh;
    CHECK(201, pthread_create(&gh, NULL, goneHome, NULL) == 0);
    pthread_join(gh, NULL);
    CHECK(202, goneIo && goneRefs == 1);
    kama_net_release(goneIo);                                // frees the record and the scheduler it held
    CHECK(20, 1);

    CHECK(210, pairUp());
    kama_sched_detach(kama_sched_spawn(netWriteTimeout, 0, 0));
    kama_sched_run();
    CHECK(21, noChanges);
    kama_net_release(nio); nio = NULL;

    {
        struct sockaddr_in to[2]; memset(to, 0, sizeof to);
        int ls = socket(AF_INET, SOCK_STREAM, 0), dead = socket(AF_INET, SOCK_STREAM, 0);
        socklen_t l = sizeof to[0];
        to[0].sin_family = to[1].sin_family = AF_INET;
        to[0].sin_addr.s_addr = to[1].sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(220, bind(ls, (struct sockaddr*)&to[0], l) == 0 && listen(ls, 4) == 0 && getsockname(ls, (struct sockaddr*)&to[0], &l) == 0);
        l = sizeof to[1];
        CHECK(221, bind(dead, (struct sockaddr*)&to[1], l) == 0 && getsockname(dead, (struct sockaddr*)&to[1], &l) == 0);
        close(dead);                                         // a port nothing listens on
        kama_sched_detach(kama_sched_spawn(netConnect, to, 0));
        kama_sched_run();
        CHECK(22, conOk && conRefused);
        close(ls);
    }

    CHECK(31, pairUp() && send(np[1], "a", 1, 0) == 1);
    kama_sched_detach(kama_sched_spawn(netShortReader, 0, 0));
    kama_sched_detach(kama_sched_spawn(netShortWriter, 0, 0));
    kama_sched_run();
    CHECK(30, shortFirst && shortAgain && shortEagains == !EDGE && shortLate && shortTimedOut && shortNb);
    kama_net_release(nio); nio = NULL;

    CHECK(33, pairUp() && send(np[1], "z", 1, 0) == 1 && shutdown(np[1], SHUT_WR) == 0);
    kama_sched_detach(kama_sched_spawn(netShortEof, 0, 0));
    kama_sched_run();
    CHECK(32, eofShort && eofSeen);
    kama_net_release(nio); nio = NULL;
    kama_net_close(np[0], NULL); kama_net_close(np[1], NULL); np[0] = np[1] = 0;

    CHECK(340, pipeUp());
    pmode = KAMA_FILE_OURS;
    kama_sched_detach(kama_sched_spawn(pipeOurs, 0, 0));
    kama_sched_detach(kama_sched_spawn(pipeWriter, 0, 0));
    kama_sched_detach(kama_sched_spawn(pipeTicker, 0, 0));
    kama_sched_run();
    CHECK(34, pgot == 42 && pticks >= 2 && pio && (pmode & KAMA_NET_KAMA_NB) && nonBlocking(pp[0]) && self->refs == baseRefs + 1);
    kama_file_settle(pp[0], &pio, &pmode);
    CHECK(341, !pio && !(pmode & (KAMA_FILE_OURS | KAMA_NET_KAMA_NB)) && !nonBlocking(pp[0]) && self->refs == baseRefs);

    CHECK(350, pipeUp());
    kama_sched_detach(kama_sched_spawn(pipeInherited, 0, 0));
    kama_sched_detach(kama_sched_spawn(pipeWriter, 0, 0));
    kama_sched_detach(kama_sched_spawn(pipeTicker, 0, 0));
    kama_sched_run();
    CHECK(35, pgot == 42 && pticks >= 2 && !pio && (pmode & KAMA_FILE_STREAM) && !nonBlocking(pp[0]) && self->refs == baseRefs);
    close(pp[0]); close(pp[1]); pp[0] = pp[1] = 0;

    kama_sched_detach(kama_sched_spawn(devNull, 0, 0));
    kama_sched_run();
    CHECK(36, nullEof && self->refs == baseRefs);

    {
        int ends[2] = { -1, -1 };
        CHECK(371, pipe(ends) == 0);
        pdone = 0; pticks = 0; procEndWr = ends[1];
        const pid_t kid = fork();
        if (kid == 0) { char c; close(ends[1]); while (read(ends[0], &c, 1) > 0) { } _exit(7); }   // to its pipe's end
        if (ends[0] >= 0) close(ends[0]);
        CHECK(370, kid > 0);
        kama_isolate_t ender = kama_isolate_spawn(procEnder, NULL, 0);
        kama_sched_detach(kama_sched_spawn(procWaiter, (void*)(intptr_t)kid, 0));
        kama_sched_detach(kama_sched_spawn(pipeTicker, 0, 0));
        kama_sched_run();
        kama_isolate_join(ender);
        CHECK(37, procStatus == 7 && pticks >= 3 && self->refs == baseRefs);
        if (!(procStatus == 7 && pticks >= 3)) fprintf(stderr, "check 37: status %d, %ld ticks\n", procStatus, pticks);
    }
    {
        pdone = 0;
        const pid_t kid = fork();
        if (kid == 0) { usleep(5000); _exit(8); }
        CHECK(380, kid > 0);
        kama_sched_detach(kama_sched_spawn(procWaiter, (void*)(intptr_t)kid, 0));
        kama_sched_detach(kama_sched_spawn(alwaysReady, 0, 0));
        kama_sched_run();
        CHECK(38, procStatus == 8 && readyTurns < READY_LIMIT && self->refs == baseRefs);
    }
#endif

    chA = chanOf(0); chB = chanOf(0);
    kama_sched_detach(kama_sched_spawn(chanPong, 0, 0));
    kama_sched_detach(kama_sched_spawn(chanPing, 0, 0));
    kama_sched_run();
    CHECK(23, pingSum == 501500 && pongN == 1000);
    chanEnd(chA, 0, 1); chanEnd(chB, 1, 1);

    chR = chanOf(1);
    kama_isolate_t rs = kama_isolate_spawn(chanRemoteSender, NULL, 0);   // another thread, through kama's own seam
    kama_sched_detach(kama_sched_spawn(chanRemoteWaiter, 0, 0));
    kama_sched_detach(kama_sched_spawn(chanTicker, 0, 0));
    kama_sched_run();
    kama_isolate_join(rs);
    CHECK(24, remoteGot == 24 && chanTicks >= 3);
    chanEnd(chR, 1, 1);

    chF = chanOf(1);
    kama_sched_detach(kama_sched_spawn(chanFeeder, 0, 0));
    kama_sched_detach(kama_sched_spawn(chanEater, 0, 0));
    kama_sched_run();
    CHECK(25, fedSum == 5050 && fedInOrder);
    chanEnd(chF, 0, 1);

    timedRound();
    CHECK(26, timedOutOk && timedGot == 26 && timedTicksAtTimeout > 0
              && spansHoldAgain(timedRound, timedSpan, &timedSpans, 1000000, 26));

    chC = chanOf(1);
    for (int i = 0; i < 3; i++) kama_sched_detach(kama_sched_spawn(chanClosedWaiter, 0, 0));
    kama_sched_detach(kama_sched_spawn(chanCloser, 0, 0));
    kama_sched_run();
    CHECK(27, closedSeen == 3);
    chanEnd(chC, 0, 1);

    chS = chanOf(1);
    kama_isolate_t se = kama_isolate_spawn(chanSlowEater, NULL, 0);
    kama_sched_detach(kama_sched_spawn(chanStuffer, 0, 0));
    kama_sched_run();
    kama_isolate_join(se);
    CHECK(28, stuffed >= 3 && undelivered);
    chanEnd(chS, 1, 0);

    kama_isolate_t ih = kama_isolate_spawn(isoChild, NULL, 0);
    kama_sched_detach(kama_sched_spawn(isoJoiner, ih, 0));
    kama_sched_detach(kama_sched_spawn(isoTicker, 0, 0));
    kama_sched_run();
    CHECK(29, isoJoined && isoTicks >= 3);

    shortRound();
    CHECK(44, spansHoldAgain(shortRound, shortSpan, &shortN, 100000, 44));   // never early, and no tick

    childOut = 0;
    kama_fiber* c = kama_sched_spawn(child, (void*)(intptr_t)7, 0);
    kama_sched_join(c);                                       // on the root: the park runs `child`
    CHECK(11, childOut == 14);

    dRoot = kama_fiber_current();
    dFirst = kama_sched_spawn(dWakesRoot, 0, 0);
    kama_fiber* dNext = kama_sched_spawn(dSecond, 0, 0);
    kama_sched_park();                                        // runs `dFirst`, which wakes this root and parks
    dSecondBeforeRoot = dSecondRan;
    kama_sched_unpark(dFirst);
    kama_sched_join(dFirst); kama_sched_join(dNext);
    CHECK(40, !dSecondBeforeRoot && dSecondRan);

    dChainEnded = 0;
    kama_fiber* dParker = kama_sched_spawn(dParksInto, 0, 0);
    kama_fiber* dEnder = kama_sched_spawn(dLast, 0, 0);
    kama_sched_join(dEnder);                                  // `dParker` parks straight into `dEnder`, which ends: on this root
    CHECK(41, dChainEnded == 1);
    kama_sched_unpark(dParker);
    kama_sched_join(dParker);
    CHECK(42, dChainEnded == 2);

    tSideA = kama_sched_spawn(tSide, &tSideB, 0);
    tSideB = kama_sched_spawn(tSide, &tSideA, 0);
    kama_fiber* tSleep = kama_sched_spawn(tSleeper, 0, 0);
    kama_sched_join(tSleep);                                  // the sides park into each other with the sleep's timer set
    kama_sched_join(tSideA); kama_sched_join(tSideB);
    CHECK(48, tWoke && tTurns < 100000000L);

    kama_fiber_scope sc = { 0, 0 };
    for (int i = 0; i < 100; i++) kama_sched_scopeSpawn(&sc, counted, (void*)(intptr_t)i, 64 << 10);
    kama_sched_scopeWait(&sc);
    CHECK(12, scoped == 100 && !sc.head && !sc.waiter);

    const uint64_t t1 = kama_now_mono_ns();
    kama_sched_sleep(2000000);                                // a timed park on the root, nothing else live
    CHECK(13, kama_now_mono_ns() - t1 >= 2000000);

    kama_fiber_scope outer = { 0, 0 };
    kama_sched_scopeSpawn(&outer, nest, 0, 0);                // a scope inside a fiber, inside a scope on the root
    kama_sched_scopeWait(&outer);
    CHECK(14, nested);

#if !defined(KAMA_FIBER_WIN)
    {
        kama_fiber* c1 = kama_sched_spawn(idleFiber, 0, 64 << 10);
        kama_fiber* c2 = kama_sched_spawn(idleFiber, 0, 64 << 10);
        const size_t pg = (size_t)sysconf(_SC_PAGESIZE);
        const char* s1 = (const char*)c1->sp; const char* s2 = (const char*)c2->sp;
        CHECK(281, (uintptr_t)s1 % pg != (uintptr_t)s2 % pg
                   && s1 > c1->lo && s1 < c1->lo + c1->size && s2 > c2->lo && s2 < c2->lo + c2->size
                   && (size_t)(s1 - c1->lo) >= (size_t)(64 << 10) && (size_t)(s2 - c2->lo) >= (size_t)(64 << 10));
        kama_sched_detach(c1); kama_sched_detach(c2);
        kama_sched_run();
    }
#endif
    for (int i = 0; i < 10000; i++) kama_sched_detach(kama_sched_spawn(brief, (void*)(intptr_t)i, 64 << 10));
    kama_sched_run();
    CHECK(9, many == 10000);
    CHECK(39, kama_sched_current()->ios == 0);                // every record a check made was counted back out: KR-264
    kama_sched_destroy();
    return failed;
}
