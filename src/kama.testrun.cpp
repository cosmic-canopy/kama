// `kama test`'s runner (KR-747): kama.testrun.h says what it is for.
//
// A PROCESS EACH, because a process is what contains every way a test can end: a panic, a crash in C, a sanitizer's
// report, an `exit`, a hang. Nothing a test does reaches the next one.
//
// The tests that share a fixture's value are the exception, which the source asks for: one process runs them in order. The
// first that fails ends it, and the ones it had not reached go to a new process, with a value made again.
//
// Its output goes to a FILE and not a pipe. A process the test started and left behind keeps a pipe open, and a reader
// waiting for the pipe's end would wait on it; the file is read when the test's own process has ended.
//
// What a test started ends with it: on POSIX the test leads a process group of its own, on Windows it is put in a job,
// and either is ended whole. So the terminal's Ctrl-C no longer reaches the tests by itself, and the runner passes it on.
//
// A TU of its own for the reason kama.stack.cpp is one: <windows.h> cannot share a TU with kama.parser.hpp's token enum.
#include "kama.testrun.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <random>

#ifdef _WIN32
  #include <windows.h>
  #include "kama.winpath.h"
#else
  #include <cerrno>
  #include <csignal>
  #include <fcntl.h>
  #include <poll.h>
  #include <spawn.h>
  #include <sys/wait.h>
  #include <unistd.h>
  extern char** environ;
#endif

namespace {

using Clock = std::chrono::steady_clock;

// How a process ended, in the words a reason is made of.
struct Ended {
    bool        clean = false;     // status 0
    bool        aborted = false;   // as a panic ends one
    std::string how;               // "with status 3", "by SIGSEGV"
};

struct Child {
    std::vector<size_t> slots;     // its tests, by their places in `chosen`
    std::string       out;
    Clock::time_point start, deadline;
    bool              timedOut = false;
#ifdef _WIN32
    HANDLE            process = nullptr, job = nullptr;
#else
    pid_t             pid = -1;
#endif
};

// ---- starting a test's process, waiting for one, and ending one -------------------------------------------------------
#ifdef _WIN32

std::wstring wide(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
// One argument as the C runtime reads it back: quoted, a `"` escaped, and the backslashes before one doubled.
std::string quoted(const std::string& a)
{
    std::string q = "\"";
    size_t slashes = 0;
    for (char c : a) {
        if (c == '\\') { ++slashes; q += c; continue; }
        if (c == '"') q.append(slashes + 1, '\\');
        slashes = 0;
        q += c;
    }
    q.append(slashes, '\\');
    return q + "\"";
}
std::string systemWords(const char* call) { return std::string(call) + " failed (error " + std::to_string(GetLastError()) + ")"; }

// Ctrl-C and Ctrl-Break stop the run, from a thread of the console's own; closing the window ends kama, and each job ends
// with kama's handle to it.
HANDLE gWake = nullptr;
volatile LONG gStop = 0;
BOOL WINAPI onControl(DWORD what)
{
    if (what != CTRL_C_EVENT && what != CTRL_BREAK_EVENT) return FALSE;
    InterlockedExchange(&gStop, 2);   // SIGINT's number, so the status is 130 as it is elsewhere
    SetEvent(gWake);
    return TRUE;
}
struct Watch {
    Watch()
    {
        // A crash is a failed test, never a dialog that waits for a click: the mode is inherited.
        SetErrorMode(SetErrorMode(0) | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        gStop = 0;
        gWake = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        SetConsoleCtrlHandler(onControl, TRUE);
    }
    ~Watch() { SetConsoleCtrlHandler(onControl, FALSE); if (gWake) CloseHandle(gWake); gWake = nullptr; }
    int stopped() const { return (int)gStop; }
};
// One wait covers 64 handles, and one of them is gWake.
int mostAtOnce() { return MAXIMUM_WAIT_OBJECTS - 1; }

bool startChild(const std::vector<std::string>& argv, const std::string& dir, Child& c, std::string& why)
{
    std::string line;
    for (size_t i = 0; i < argv.size(); ++i) line += (i ? " " : "") + (i == 1 ? argv[i] : quoted(argv[i]));   // [1]: kama_test.h
    SECURITY_ATTRIBUTES inherit = { sizeof inherit, nullptr, TRUE };
    HANDLE out = CreateFileW(wide(kama_win_ospath(c.out)).c_str(), FILE_APPEND_DATA | SYNCHRONIZE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) { why = systemWords("CreateFile"); return false; }
    HANDLE in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in; si.hStdOutput = out; si.hStdError = out;
    PROCESS_INFORMATION pi;
    std::wstring w = wide(line), at = wide(dir);
    // Suspended until it is in the job, so nothing it starts is outside.
    const BOOL ok = CreateProcessW(wide(argv[0]).c_str(), &w[0], nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr,
                                   dir.empty() ? nullptr : at.c_str(), &si, &pi);
    if (!ok) why = systemWords("CreateProcess");
    CloseHandle(out);
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (!ok) return false;
    c.process = pi.hProcess;
    c.job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (c.job) {
        SetInformationJobObject(c.job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
        AssignProcessToJobObject(c.job, c.process);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return true;
}
void endChild(Child& c)
{
    if (c.job) TerminateJobObject(c.job, 1);
    TerminateProcess(c.process, 1);
}
void waitForAny(const std::vector<std::unique_ptr<Child>>& live, int ms)
{
    HANDLE hs[MAXIMUM_WAIT_OBJECTS];
    DWORD n = 0;
    for (auto& c : live) hs[n++] = c->process;
    if (gWake && !gStop) hs[n++] = gWake;
    WaitForMultipleObjects(n, hs, FALSE, (DWORD)ms);
}
bool hasEnded(Child& c, Ended& e)
{
    if (WaitForSingleObject(c.process, 0) != WAIT_OBJECT_0) return false;
    DWORD code = 1;
    GetExitCodeProcess(c.process, &code);
    if (c.job) { TerminateJobObject(c.job, 1); CloseHandle(c.job); }   // what it left behind
    CloseHandle(c.process);
    e.clean = code == 0;
    e.aborted = code == 3 || code == 0xC0000409u;   // abort() in msvcrt and in the UCRT
    char b[64];
    if (code == 0xC0000005u) snprintf(b, sizeof b, "by an access violation");
    else if (code == 0xC00000FDu) snprintf(b, sizeof b, "by a stack overflow");
    else snprintf(b, sizeof b, code >= 0x80000000u ? "with status 0x%08lX" : "with status %lu", (unsigned long)code);
    e.how = b;
    return true;
}
FILE* openOutput(const std::string& p) { return _wfopen(wide(kama_win_ospath(p)).c_str(), L"rb"); }
void removeOutput(const std::string& p)
{
    // A process the job has just ended can hold the file for a moment.
    const std::wstring w = wide(kama_win_ospath(p));
    for (int i = 0; i < 200 && !DeleteFileW(w.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND; ++i) Sleep(5);
}

#else

int gWake[2] = { -1, -1 };
volatile sig_atomic_t gStop = 0;
void onSignal(int s)
{
    const int e = errno;
    if (s != SIGCHLD) gStop = s;
    const char c = 0;
    if (write(gWake[1], &c, 1) < 0) { }   // full: the loop is waking already
    errno = e;
}

// A child's end and a signal that stops the run both wake the one wait below, through a pipe the handler writes.
struct Watch {
    struct sigaction old[4];
    static int which(int i) { static const int s[4] = { SIGCHLD, SIGINT, SIGTERM, SIGHUP }; return s[i]; }
    Watch()
    {
        gStop = 0;
        if (pipe(gWake) != 0) gWake[0] = gWake[1] = -1;
        for (int fd : gWake) if (fd >= 0) { fcntl(fd, F_SETFD, FD_CLOEXEC); fcntl(fd, F_SETFL, O_NONBLOCK); }
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = onSignal;
        sigemptyset(&sa.sa_mask);
        for (int i = 0; i < 4; ++i) {
            sigaction(which(i), nullptr, &old[i]);
            if (i > 0 && old[i].sa_handler == SIG_IGN) continue;   // `nohup kama test` stays under way
            sigaction(which(i), &sa, nullptr);
        }
    }
    ~Watch()
    {
        for (int i = 0; i < 4; ++i) sigaction(which(i), &old[i], nullptr);
        for (int& fd : gWake) { if (fd >= 0) close(fd); fd = -1; }
    }
    int stopped() const { return gStop; }
};
int mostAtOnce() { return 1024; }

bool startChild(const std::vector<std::string>& argv, const std::string& dir, Child& c, std::string& why)
{
    std::vector<char*> av;
    for (const std::string& a : argv) av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, c.out.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0600);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    (void)dir;   // the runner is there itself: see runTests
    sigset_t none, def;
    sigemptyset(&none);
    sigemptyset(&def);
    for (int s : { SIGCHLD, SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGPIPE }) sigaddset(&def, s);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &def);
    posix_spawnattr_setpgroup(&at, 0);
    short flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;   // macOS: no descriptor of kama's reaches a test
#endif
    posix_spawnattr_setflags(&at, flags);
    const int rc = posix_spawn(&c.pid, av[0], &fa, &at, av.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    if (rc != 0) why = strerror(rc);
    return rc == 0;
}
void endChild(Child& c) { kill(-c.pid, SIGKILL); }
void waitForAny(const std::vector<std::unique_ptr<Child>>&, int ms)
{
    struct pollfd p = { gWake[0], POLLIN, 0 };
    if (poll(&p, 1, ms) > 0) { char b[256]; while (read(gWake[0], b, sizeof b) > 0) { } }
}
bool hasEnded(Child& c, Ended& e)
{
    // Asked without reaping it: until it is reaped its number is no other group's, so what it left behind can be ended.
    siginfo_t si;
    memset(&si, 0, sizeof si);
    if (waitid(P_PID, (id_t)c.pid, &si, WEXITED | WNOHANG | WNOWAIT) != 0 || si.si_pid != c.pid) return false;
    endChild(c);
    int st = 0;
    while (waitpid(c.pid, &st, 0) < 0 && errno == EINTR) { }
    if (WIFEXITED(st)) {
        e.clean = WEXITSTATUS(st) == 0;
        e.how = "with status " + std::to_string(WEXITSTATUS(st));
        return true;
    }
    const int s = WTERMSIG(st);
    e.aborted = s == SIGABRT;
    static const std::pair<int, const char*> names[] = { { SIGABRT, "SIGABRT" }, { SIGSEGV, "SIGSEGV" }, { SIGBUS, "SIGBUS" },
        { SIGILL, "SIGILL" }, { SIGFPE, "SIGFPE" }, { SIGTRAP, "SIGTRAP" }, { SIGKILL, "SIGKILL" }, { SIGTERM, "SIGTERM" },
        { SIGPIPE, "SIGPIPE" }, { SIGINT, "SIGINT" }, { SIGHUP, "SIGHUP" }, { SIGALRM, "SIGALRM" }, { SIGXCPU, "SIGXCPU" } };
    e.how = "by signal " + std::to_string(s);
    for (auto& n : names) if (n.first == s) e.how = std::string("by ") + n.second;
    return true;
}
FILE* openOutput(const std::string& p) { return fopen(p.c_str(), "rb"); }
void removeOutput(const std::string& p) { remove(p.c_str()); }

#endif

// ---- what a process printed -------------------------------------------------------------------------------------------
// A test that prints without end is stopped by its timeout, and its file can be gigabytes by then, so the file is read in
// pieces and the end of it kept.
const size_t kKept = 256 * 1024;

// What a program said of one of its tests, and what the test printed.
struct Said {
    std::string step;        // the last of kama_test.h's words that says where the test is, "" before any
    bool        skipped = false, failed = false, unmade = false;
    std::string why;         // ...of those three
    double      from = 0, to = 0;   // seconds since the program began: when it came to the test, and its last word of it
    std::string text;
    uint64_t    left = 0;    // bytes of the text's start that are not kept
    void add(const char* s, size_t n)
    {
        text.append(s, n);
        if (text.size() <= 2 * kKept) return;
        left += text.size() - kKept;
        text.erase(0, text.size() - kKept);
    }
    std::string output() const
    {
        std::string t = text;
        uint64_t cut = left;
        if (t.size() > kKept) { cut += t.size() - kKept; t.erase(0, t.size() - kKept); }
        const size_t line = cut ? t.find('\n') + 1 : 0;   // from the start of a line, when it has one
        cut += line; t.erase(0, line);
        return cut ? "(" + std::to_string(cut) + " bytes before this are left out)\n" + t : t;
    }
};
struct Heard {
    std::map<size_t, Said> tests;   // by number
    size_t                 now;     // the one the program is at, or was at when it ended
    size_t                 count;   // no test has this number
    void report(const std::string& line)
    {
        char what[16];
        unsigned long long n = 0, ms = 0;
        int read = 0;
        if (sscanf(line.c_str(), "%15s %llu %llu%n", what, &n, &ms, &read) != 3 || n >= count) return;
        Said& s = tests[(size_t)n];
        s.to = (double)ms / 1000;
        if (now != (size_t)n) { s.from = s.to; now = (size_t)n; }
        const std::string w = what;
        if (w == "skip") s.skipped = true;
        else if (w == "failed") s.failed = true;
        else if (w == "unmade") s.unmade = true;
        else { s.step = w; return; }
        if ((size_t)read + 1 < line.size()) s.why = line.substr((size_t)read + 1);
    }
};

Heard readOutput(const std::string& path, const std::string& token, size_t first, size_t count)
{
    Heard heard;
    heard.now = first; heard.count = count;
    FILE* f = openOutput(path);
    if (!f) return heard;
    const std::string mark = "\x1E" + token + " ";
    std::string buf;
    std::vector<char> piece(64 * 1024);
    auto text = [&](size_t n) { heard.tests[heard.now].add(buf.data(), n); };
    for (bool more = true; more;) {
        const size_t n = fread(piece.data(), 1, piece.size(), f);
        more = n > 0;
        buf.append(piece.data(), n);
        for (;;) {
            const size_t at = buf.find(mark);
            if (at == std::string::npos) {
                // The tail may be the start of a report whose rest has not been read.
                const size_t keep = more ? std::min(buf.size(), mark.size() - 1) : 0;
                text(buf.size() - keep);
                buf.erase(0, buf.size() - keep);
                break;
            }
            text(at);
            const size_t end = buf.find('\n', at);
            if (end == std::string::npos && more) { buf.erase(0, at); break; }
            if (end != std::string::npos) heard.report(buf.substr(at + mark.size(), end - at - mark.size()));
            buf.erase(0, end == std::string::npos ? end : end + 1);
        }
    }
    fclose(f);
    return heard;
}

// The last panic a test printed, from its line to the end: the runtime writes `kama: `, or an assertion's own words, at the
// start of a line (kama_runtime.h). An earlier one was recovered from, by an `@onPanic` region.
std::string lastPanic(const std::string& text)
{
    size_t at = std::string::npos;
    for (const std::string lead : { "kama: ", "assertion failed: " })
        for (size_t p = text.rfind(lead); p != std::string::npos; p = p ? text.rfind(lead, p - 1) : std::string::npos)
            if (p == 0 || text[p - 1] == '\n') { at = at == std::string::npos ? p : std::max(at, p); break; }
    return at == std::string::npos ? std::string() : text.substr(at);
}
// ...its first line as a reason says it: an assertion's as it is, and any other with the words that say it is a panic.
std::string panicWhy(const std::string& panic)
{
    std::string s = panic.substr(0, panic.find('\n'));
    for (const std::string lead : { "kama: ", "panic: " }) if (s.compare(0, lead.size(), lead) == 0) s.erase(0, lead.size());
    return s.compare(0, 18, "assertion failed: ") == 0 ? s : "it panicked: " + s;
}

int limitOf(const TestCase& t, const TestRun& run) { return t.timeout ? t.timeout : run.timeout; }

// The test its process was at when it ended.
TestResult judge(const TestCase& t, const Said& said, const Ended& end, bool timedOut, int limit)
{
    TestResult r;
    r.output = said.output();
    const std::string panic = lastPanic(said.text);
    const bool ok = said.step == "ok", panicked = !end.clean && !panic.empty() && !ok && !said.failed;
    if (panicked) r.panic = panic.substr(0, panic.find('\n'));
    // What the program was doing for the test, when that was not the test itself.
    const std::string part = said.step == "ask"  ? "its `unless:` function `" + t.unless + "` did not answer: "
                           : said.step == "make" ? "its fixture `" + t.fixture + "` was not made: "
                           : said.step == "drop" ? "what its fixture `" + t.fixture + "` made did not drop: " : "";
    auto fail = [&](const std::string& why) { r.end = TestEnd::Failed; r.why = part + why; return r; };
    const std::string err = said.why.empty() ? "it returned an `Err`" : "it returned an `Err`: " + said.why;
    if (said.failed) { r.end = TestEnd::Failed; r.why = err; return r; }   // before anything its value did
    if (said.unmade) return fail(err);
    if (timedOut)    return fail("stopped after " + std::to_string(limit) + (limit == 1 ? " second" : " seconds"));
    if (!t.panics.empty() && part.empty()) {
        if (panicked && panic.find(t.panics) != std::string::npos) { r.end = TestEnd::Passed; return r; }
        if (panicked) return fail("`panics:` says \"" + t.panics + "\", and " + panicWhy(panic));
        if (ok)       return fail("it ended with no panic, and `panics:` says one with \"" + t.panics + "\"");
    }
    if (ok && end.clean) { r.end = TestEnd::Passed; return r; }
    if (ok)                      return fail("it passed, and the program then ended " + end.how);
    if (panicked && end.aborted) return fail(panicWhy(panic));
    if (said.step.empty())       return fail("the program ended " + end.how + " before the test began");
    if (end.how.compare(0, 2, "by") == 0) return fail("it was ended " + end.how);
    return fail("the program ended " + end.how + (part.empty() ? " before the test did" : ""));
}

// Every test of a process that has ended, in order: `tell` has the ones it settled, and `left` the ones it never reached.
void judgeAll(const std::vector<TestCase>& tests, const std::vector<size_t>& chosen, const TestRun& run, const Child& c,
              Heard heard, const Ended& end, double seconds,
              const std::function<void(size_t, TestResult)>& tell, std::vector<size_t>& left)
{
    const TestCase& last = tests[heard.now];
    TestResult lastResult = judge(last, heard.tests[heard.now], end, c.timedOut, limitOf(last, run));
    const Said& at = heard.tests[heard.now];
    lastResult.seconds = c.slots.size() == 1 ? seconds : seconds - at.from;
    const bool unmade = at.unmade || at.step == "make";   // a value they share is tried once
    for (size_t slot : c.slots) {
        const TestCase& t = tests[chosen[slot]];
        const Said& said = heard.tests[chosen[slot]];
        TestResult r;
        if (said.skipped) {
            r.end = run.noSkip ? TestEnd::Failed : TestEnd::Skipped;
            r.why = run.noSkip ? "`" + t.unless + "` skips it, and `--no-skip` was given: " + said.why : said.why;
        }
        else if (chosen[slot] == heard.now) r = lastResult;
        else if (said.step == "ok") { r.end = TestEnd::Passed; r.seconds = said.to - said.from; }
        else if (unmade) r.why = lastResult.why;
        else { left.push_back(slot); continue; }
        tell(slot, std::move(r));
    }
}

} // namespace

int runTests(const std::vector<TestCase>& tests, const std::vector<size_t>& chosen, const TestRun& run,
             const std::function<void(size_t, const TestResult&)>& done)
{
    std::random_device rd;
    char token[24];
    snprintf(token, sizeof token, "%08x%08x", (unsigned)rd(), (unsigned)rd());

#ifndef _WIN32
    // `posix_spawn` has no portable way to start a program elsewhere, so the runner goes there itself: nothing after it
    // reads a relative path.
    if (!run.dir.empty() && chdir(run.dir.c_str()) != 0) {
        fprintf(stderr, "kama test: cannot run the tests in %s: %s\n", run.dir.c_str(), strerror(errno));
        return -1;
    }
#endif

    // How far a run has come, on a terminal, on one line that each result writes over: a result is told in the list's
    // order, so a slow test early in it holds back what has ended since.
    size_t ended = 0;
    auto progress = [&](bool on) {
        if (!run.progress) return;
        if (on) fprintf(stderr, "\r%zu of %zu tests", ended, chosen.size());
        else    fprintf(stderr, "\r%30s\r", "");
        fflush(stderr);
    };
    std::vector<std::unique_ptr<TestResult>> results(chosen.size());
    size_t told = 0;
    auto finish = [&](size_t slot, TestResult r) {
        results[slot].reset(new TestResult(std::move(r)));
        ++ended;
        progress(false);
        for (; told < results.size() && results[told]; ++told) { done(chosen[told], *results[told]); results[told]->output.clear(); }
        progress(ended < chosen.size());
    };

    // Two passes: what may run beside others, then each process that has an `alone: true` test, with nothing beside it.
    struct Work { std::vector<size_t> slots; bool alone = false; };
    std::vector<Work> work;
    std::map<int, size_t> sharing;
    for (size_t i = 0; i < chosen.size(); ++i) {
        const TestCase& t = tests[chosen[i]];
        if (!t.skip.empty()) {
            TestResult r;
            r.end = TestEnd::Skipped; r.why = t.skip;
            finish(i, r);
            continue;
        }
        auto judged = run.judged.find(chosen[i]);
        if (judged != run.judged.end()) { finish(i, judged->second); continue; }
        size_t at = work.size();
        if (t.shares >= 0) at = sharing.emplace(t.shares, at).first->second;
        if (at == work.size()) work.emplace_back();
        work[at].slots.push_back(i);
        work[at].alone = work[at].alone || t.alone;
    }
    std::deque<std::vector<size_t>> beside, alone;
    for (Work& w : work) (w.alone ? alone : beside).push_back(std::move(w.slots));

    Watch watch;
    std::vector<std::unique_ptr<Child>> live;
    auto pass = [&](std::deque<std::vector<size_t>>& todo, size_t jobs) {
        while (!todo.empty() || !live.empty()) {
            while (!todo.empty() && live.size() < jobs) {
                std::unique_ptr<Child> c(new Child);
                c->slots = std::move(todo.front());
                todo.pop_front();
                const size_t first = chosen[c->slots[0]];
                c->out = run.scratch + "/" + std::to_string(first) + ".out";
                std::string word = std::string("--kama-test=") + token;
                for (size_t slot : c->slots) word += (slot == c->slots[0] ? ":" : ",") + std::to_string(chosen[slot]);
                std::vector<std::string> argv = { run.program, word };
                argv.insert(argv.end(), run.words.begin(), run.words.end());
                c->start = Clock::now();
                c->deadline = c->start + std::chrono::seconds(limitOf(tests[first], run));
                std::string why;
                if (startChild(argv, run.dir, *c, why)) { live.push_back(std::move(c)); continue; }
                for (size_t slot : c->slots) {
                    TestResult r;
                    r.why = "its process did not start: " + why;
                    finish(slot, r);
                }
            }
            if (live.empty()) continue;
            Clock::time_point soonest = Clock::time_point::max();
            for (auto& c : live) if (!c->timedOut) soonest = std::min(soonest, c->deadline);
            int ms = 1000;   // for one told to end, whose end wakes the wait
            if (soonest != Clock::time_point::max())
                ms = (int)std::max<long long>(0, std::min<long long>(60000,
                        std::chrono::duration_cast<std::chrono::milliseconds>(soonest - Clock::now()).count() + 1));
            waitForAny(live, ms);
            if (watch.stopped()) return;
            for (size_t i = 0; i < live.size();) {
                Child& c = *live[i];
                const size_t first = chosen[c.slots[0]];
                Ended e;
                if (hasEnded(c, e)) {
                    const double s = std::chrono::duration<double>(Clock::now() - c.start).count();
                    Heard heard = readOutput(c.out, token, first, tests.size());
                    removeOutput(c.out);
                    const std::unique_ptr<Child> over = std::move(live[i]);
                    live.erase(live.begin() + (long)i);
                    std::vector<size_t> left;
                    judgeAll(tests, chosen, run, *over, std::move(heard), e, s, finish, left);
                    if (!left.empty()) todo.push_front(std::move(left));
                    continue;
                }
                if (!c.timedOut && Clock::now() >= c.deadline) {
                    // A process of several tests has a limit for each, counted from when the program came to it.
                    const Heard heard = readOutput(c.out, token, first, tests.size());
                    const auto from = std::chrono::duration<double>(heard.tests.count(heard.now) ? heard.tests.at(heard.now).from : 0);
                    c.deadline = c.start + std::chrono::duration_cast<Clock::duration>(from)
                               + std::chrono::seconds(limitOf(tests[heard.now], run));
                    if (Clock::now() >= c.deadline) { c.timedOut = true; endChild(c); }
                }
                ++i;
            }
        }
    };
    pass(beside, (size_t)std::max(1, std::min(run.jobs, mostAtOnce())));
    if (!watch.stopped()) pass(alone, 1);
    if (const int s = watch.stopped()) {
        for (auto& c : live) endChild(*c);
        for (auto& c : live) { Ended e; while (!hasEnded(*c, e)) waitForAny(live, 50); removeOutput(c->out); }
        progress(false);
        return s;
    }
    return 0;
}
