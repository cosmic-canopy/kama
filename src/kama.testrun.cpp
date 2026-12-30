// `kama test`'s runner (KR-747): kama.testrun.h says what it is for.
//
// A PROCESS EACH, because a process is what contains every way a test can end: a panic, a crash in C, a sanitizer's
// report, an `exit`, a hang. Nothing a test does reaches the next one.
//
// The tests that share a fixture's value are the exception, which the source asks for: one process runs them in order. The
// first that fails ends it, and the ones it had not reached go to a new process, with a value made again.
//
// Its output goes to a FILE and not a pipe. A process the test started and left behind keeps a pipe open, and a reader
// waiting for the pipe's end would wait on it; the file is read when the test's own process has ended. What the program
// says of its tests goes to a second file (kama_test.h), so nothing a test prints is ever read for how it ended.
//
// A wasm program's process is a page of a browser, which one node process opens for each (src/webrun/runner.mjs). It leaves
// the same two files, so everything here but the start, the wait and the end is the same.
//
// What a test started ends with it: on POSIX the test leads a process group of its own, on Windows it is put in a job,
// and either is ended whole. So the terminal's Ctrl-C no longer reaches the tests by itself, and the runner passes it on.
//
// A TU of its own for the reason kama.stack.cpp is one: <windows.h> cannot share a TU with kama.parser.hpp's token enum.
#include "kama.testrun.h"
#include "kama.json.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <set>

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
    std::string how;               // "with status 3", "by SIGSEGV"
};

struct Child {
    std::vector<size_t> slots;     // its tests, by their places in `chosen`
    std::string       out, say;    // the files: what it prints, and what it says of its tests
    Clock::time_point start, look; // ...and when to read the second for a test that has run too long
    bool              timedOut = false;
    int               page = 0;    // its number, where it is one
    bool              began = false;   // ...and whether its program has said anything: a page's clock starts there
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
    for (size_t i = 0; i < argv.size(); ++i) line += (i ? " " : "") + quoted(argv[i]);
    SECURITY_ATTRIBUTES inherit = { sizeof inherit, nullptr, TRUE };
    HANDLE out = CreateFileW(wide(kama_win_ospath(c.out)).c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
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
    // What a test starts ends with it because it is in the test's job. Windows can refuse one (it ran out of something, or the job
    // kama itself was started in allows none inside it): the tests still run, and it says once what they lose.
    c.job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    const char* failed = !c.job ? "CreateJobObject"
                       : !SetInformationJobObject(c.job, JobObjectExtendedLimitInformation, &lim, sizeof lim) ? "SetInformationJobObject"
                       : !AssignProcessToJobObject(c.job, c.process) ? "AssignProcessToJobObject" : nullptr;
    static bool said = false;
    if (failed && !said) {
        said = true;
        fprintf(stderr, "kama test: a test's process cannot be put in a job, so a process it starts may outlive it: %s\n", systemWords(failed).c_str());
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
    if (n) WaitForMultipleObjects(n, hs, FALSE, (DWORD)ms); else Sleep((DWORD)ms);
}
bool hasEnded(Child& c, Ended& e)
{
    if (WaitForSingleObject(c.process, 0) != WAIT_OBJECT_0) return false;
    DWORD code = 1;
    GetExitCodeProcess(c.process, &code);
    if (c.job) { TerminateJobObject(c.job, 1); CloseHandle(c.job); }   // what it left behind
    CloseHandle(c.process);
    e.clean = code == 0;
    char b[64];
    if (code == 0xC0000005u) snprintf(b, sizeof b, "by an access violation");
    else if (code == 0xC00000FDu) snprintf(b, sizeof b, "by a stack overflow");
    else snprintf(b, sizeof b, code >= 0x80000000u ? "with status 0x%08lX" : "with status %lu", (unsigned long)code);
    e.how = b;
    return true;
}
std::string pathWord(const std::string& p) { return kama_win_ospath(p); }
FILE* openOutput(const std::string& p) { return _wfopen(wide(kama_win_ospath(p)).c_str(), L"rb"); }
bool seekTo(FILE* f, uint64_t at) { return _fseeki64(f, (long long)at, SEEK_SET) == 0; }
FILE* createFile(const std::string& p) { return _wfopen(wide(kama_win_ospath(p)).c_str(), L"wb"); }
bool renameFile(const std::string& a, const std::string& b) { return MoveFileW(wide(kama_win_ospath(a)).c_str(), wide(kama_win_ospath(b)).c_str()); }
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
    static const std::pair<int, const char*> names[] = { { SIGABRT, "SIGABRT" }, { SIGSEGV, "SIGSEGV" }, { SIGBUS, "SIGBUS" },
        { SIGILL, "SIGILL" }, { SIGFPE, "SIGFPE" }, { SIGTRAP, "SIGTRAP" }, { SIGKILL, "SIGKILL" }, { SIGTERM, "SIGTERM" },
        { SIGPIPE, "SIGPIPE" }, { SIGINT, "SIGINT" }, { SIGHUP, "SIGHUP" }, { SIGALRM, "SIGALRM" }, { SIGXCPU, "SIGXCPU" } };
    e.how = "by signal " + std::to_string(s);
    for (auto& n : names) if (n.first == s) e.how = std::string("by ") + n.second;
    return true;
}
std::string pathWord(const std::string& p) { return p; }
FILE* openOutput(const std::string& p) { return fopen(p.c_str(), "rb"); }
bool seekTo(FILE* f, uint64_t at) { return fseeko(f, (off_t)at, SEEK_SET) == 0; }
FILE* createFile(const std::string& p) { return fopen(p.c_str(), "wb"); }
bool renameFile(const std::string& a, const std::string& b) { return rename(a.c_str(), b.c_str()) == 0; }
void removeOutput(const std::string& p) { remove(p.c_str()); }

#endif

// ---- a page in a process's place --------------------------------------------------------------------------------------

std::string readWhole(const std::string& path)
{
    std::string all;
    if (FILE* f = openOutput(path)) {
        char piece[4096];
        for (size_t n; (n = fread(piece, 1, sizeof piece, f)) > 0;) all.append(piece, n);
        fclose(f);
    }
    return all;
}

// The one node process, and how many pages it has been asked for. The files each is asked and answers with are
// src/webrun/runner.mjs's to describe.
struct Pages {
    std::string dir;
    Child       runner;
    int         asked = 0;
    bool        up = false;

    std::string file(int n, const char* what) const { return dir + "/" + std::to_string(n) + "." + what; }
    bool tell(const std::string& name, const std::string& text)
    {
        FILE* f = createFile(dir + "/tell");
        const bool ok = f && fwrite(text.data(), 1, text.size(), f) == text.size();
        return f && fclose(f) == 0 && ok && renameFile(dir + "/tell", name);   // whole when the runner sees it
    }
    bool start(const std::vector<std::string>& command, std::string& why)
    {
        std::vector<std::string> argv = command;
        argv.push_back("--tests=" + dir);
        runner.out = dir + "/runner.out";
        return up = startChild(argv, "", runner, why);
    }
    bool open(const std::vector<std::string>& args, Child& c, std::string& why)
    {
        c.page = ++asked;
        c.out = file(c.page, "out"); c.say = file(c.page, "say");
        Json list = Json::array();
        for (const std::string& a : args) list.push(a);
        if (tell(file(c.page, "go"), serialize(list))) return true;
        why = "cannot write into " + dir;
        return false;
    }
    void stop(const Child& c) { tell(file(c.page, "stop"), ""); }
    bool ended(const Child& c, Ended& e)
    {
        const std::string how = readWhole(file(c.page, "end"));
        if (how.empty()) return false;
        e.clean = how == "exit 0";
        e.how = how.compare(0, 5, "exit ") == 0 ? "with status " + how.substr(5)
              : how == "abort"   ? "by an abort"
              : how == "error"   ? "by an error that nothing caught"
              : how == "closed"  ? "by its page going away"
              : how == "browser" ? "by the browser ending" : "by the runner";
        return true;
    }
    bool gone() { Ended e; return !up || (up = !hasEnded(runner, e), !up); }
    void close()
    {
        if (gone()) return;
        tell(dir + "/quit", "");
        const std::vector<std::unique_ptr<Child>> none;
        for (const Clock::time_point t = Clock::now(); Clock::now() - t < std::chrono::seconds(15); waitForAny(none, 20)) if (gone()) return;
        endChild(runner);
        while (!gone()) waitForAny(none, 20);
    }
};

// ---- what a process said and printed ----------------------------------------------------------------------------------

// What a program said of one of its tests, in kama_test.h's words.
struct Said {
    std::string step;        // the last of them that says where the test is, "" before any
    bool        skipped = false, failed = false, unmade = false, panicked = false;
    std::string why;         // ...what goes with the first three
    std::string panic, place;
    double      from = 0, to = 0;   // seconds since the program began: when it came to the test, and its last word of it
    std::vector<std::pair<uint64_t, uint64_t>> printed;   // where in the program's output the test's own is
};
struct Heard {
    std::map<size_t, Said> tests;   // by number
    size_t                 now;     // the one the program is at, or was at when it ended
};

Heard readReports(const std::string& path, size_t first, size_t count)
{
    Heard heard;
    heard.now = first;
    const uint64_t rest = UINT64_MAX;
    heard.tests[first].printed.push_back({ 0, rest });
    FILE* f = openOutput(path);
    if (!f) return heard;
    std::string all;
    std::vector<char> piece(64 * 1024);
    for (size_t n; (n = fread(piece.data(), 1, piece.size(), f)) > 0;) all.append(piece.data(), n);
    fclose(f);
    for (size_t p = 0; p < all.size();) {
        // The last may be cut short: the program can end while another of its threads is writing one.
        const size_t nl = all.find('\n', p);
        if (nl == std::string::npos) break;
        char word[16];
        unsigned long long n = 0, ms = 0, at = 0, len = 0;
        if (sscanf(all.substr(p, nl - p).c_str(), "%15s %llu %llu %llu %llu", word, &n, &ms, &at, &len) != 5 || n >= count
            || len > all.size() - nl - 1) break;
        const std::string w = word, text = all.substr(nl + 1, (size_t)len);
        p = nl + 1 + (size_t)len;
        if (heard.now != (size_t)n) {
            heard.tests[heard.now].printed.back().second = at;
            heard.now = (size_t)n;
            heard.tests[heard.now].printed.push_back({ at, rest });
            heard.tests[heard.now].from = (double)ms / 1000;
        }
        Said& s = heard.tests[(size_t)n];
        s.to = (double)ms / 1000;
        if (w == "panic")       { s.panicked = true; s.panic = text; }
        else if (w == "place")  s.place = text;
        else if (w == "skip")   { s.skipped = true; s.why = text; }
        else if (w == "failed") { s.failed = true;  s.why = text; }
        else if (w == "unmade") { s.unmade = true;  s.why = text; }
        else s.step = w;
    }
    return heard;
}

// The last 256 KB of what a test printed: one that prints without end is stopped by its timeout, and its file can be
// gigabytes by then.
std::string readPrinted(const std::string& path, const Said& said)
{
    const size_t kKept = 256 * 1024;
    FILE* f = openOutput(path);
    if (!f) return "";
    std::string text;
    uint64_t left = 0;
    // To the end of the file for the last, and never past it: a process the test started can have cut the file short.
    std::vector<char> buf(kKept);
    for (size_t i = said.printed.size(); i-- > 0;) {
        uint64_t from = said.printed[i].first, to = said.printed[i].second;
        if (to == UINT64_MAX) {
            fseek(f, 0, SEEK_END);
#ifdef _WIN32
            to = (uint64_t)std::max(0LL, _ftelli64(f));
#else
            to = (uint64_t)std::max<off_t>(0, ftello(f));
#endif
        }
        if (to <= from) continue;
        const uint64_t want = std::min<uint64_t>(to - from, kKept - text.size());
        left += to - from - want;
        if (!want || !seekTo(f, to - want)) continue;
        text.insert(0, buf.data(), fread(buf.data(), 1, (size_t)want, f));
    }
    fclose(f);
    if (!left) return text;
    const size_t line = text.find('\n') + 1;   // from the start of a line, when it has one
    return "(" + std::to_string(left + line) + " bytes before this are left out)\n" + text.substr(line);
}

// A reason is one line.
std::string oneLine(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    for (char& c : s) if (c == '\n' || c == '\r') c = ' ';
    return s;
}
// ...and a panic's: an assertion's as it is, and any other with the words that say it is a panic.
std::string panicWhy(const Said& said)
{
    std::string s = oneLine(said.panic);
    if (s.compare(0, 7, "panic: ") == 0) s.erase(0, 7);
    if (s.compare(0, 18, "assertion failed: ") != 0) s = "it panicked: " + s;
    return said.place.empty() ? s : s + " (" + said.place + ")";
}
// The line the runtime printed of it (kama__fail).
std::string panicLine(const Said& said)
{
    return (said.panic.compare(0, 18, "assertion failed: ") == 0 ? "" : "kama: ") + said.panic
         + (said.place.empty() ? "" : " (" + said.place + ")");
}

int limitOf(const TestCase& t, const TestRun& run) { return t.timeout ? t.timeout : run.timeout; }

// The test its process was at when it ended.
TestResult judge(const TestCase& t, const Said& said, const Ended& end, bool timedOut, int limit)
{
    TestResult r;
    const bool ok = said.step == "ok", panicked = said.panicked && !ok;
    // What the program was doing for the test, when that was not the test itself.
    const std::string part = said.step == "ask"  ? "its `unless:` function `" + t.unless + "` did not answer: "
                           : said.step == "make" ? "its fixture `" + t.fixture + "` was not made: "
                           : said.step == "drop" ? "what its fixture `" + t.fixture + "` made did not drop: " : "";
    auto fail = [&](const std::string& why) { r.end = TestEnd::Failed; r.why = part + why; return r; };
    auto failPanic = [&](const std::string& why) { r.panic = panicLine(said); return fail(why + panicWhy(said)); };
    const std::string err = said.why.empty() ? "it returned an `Err`" : "it returned an `Err`: " + oneLine(said.why);
    if (said.failed) { r.end = TestEnd::Failed; r.why = err; return r; }   // before anything its value did
    if (said.unmade) return fail(err);
    if (timedOut && !limit) return fail("its page did not begin");
    if (timedOut)    return fail("stopped after " + std::to_string(limit) + (limit == 1 ? " second" : " seconds"));
    if (!t.panics.empty() && part.empty()) {
        if (panicked && said.panic.find(t.panics) != std::string::npos) { r.end = TestEnd::Passed; return r; }
        if (panicked) return failPanic("`panics:` says \"" + t.panics + "\", and ");
        if (ok)       return fail("it ended with no panic, and `panics:` says one with \"" + t.panics + "\"");
    }
    if (ok && end.clean) { r.end = TestEnd::Passed; return r; }
    if (ok)                      return fail("it passed, and the program then ended " + end.how);
    if (panicked)                return failPanic("");
    if (said.step.empty())       return fail("the program ended " + end.how + " before the test began");
    if (end.how.compare(0, 2, "by") == 0) return fail("it was ended " + end.how);
    return fail("the program ended " + end.how + (part.empty() ? " before the test did" : ""));
}

// Every test of a process that has ended, in order: `tell` has the ones it settled, and `left` the ones it never reached.
void judgeAll(const std::vector<TestCase>& tests, const std::vector<size_t>& chosen, const TestRun& run, const Child& c,
              Heard heard, const Ended& end, double seconds,
              const std::function<void(size_t, TestResult)>& tell, std::vector<size_t>& left)
{
    const Said at = heard.tests[heard.now];
    const bool unmade = at.unmade || at.step == "make";   // a value they share is tried once
    Ended passed;
    passed.clean = true;
    for (size_t slot : c.slots) {
        const TestCase& t = tests[chosen[slot]];
        const Said& said = heard.tests[chosen[slot]];
        const bool last = chosen[slot] == heard.now;
        TestResult r;
        if (said.skipped) {
            r.end = run.noSkip ? TestEnd::Failed : TestEnd::Skipped;
            r.why = (run.noSkip ? "`" + t.unless + "` skips it, and `--no-skip` was given: " : "") + oneLine(said.why);
        }
        else if (last) r = judge(t, said, end, c.timedOut, c.page && !c.began ? 0 : limitOf(t, run));
        else if (said.step == "ok") r = judge(t, said, passed, false, 0);
        else if (unmade) r = judge(t, at, end, c.timedOut, limitOf(tests[heard.now], run));
        else { left.push_back(slot); continue; }
        // A page is seen to begin and end a moment late, and says when it did.
        r.seconds = c.page ? said.to - said.from : c.slots.size() == 1 ? seconds : last ? seconds - at.from : said.to - said.from;
        if (r.end == TestEnd::Failed && (last || !unmade || said.skipped)) r.output = readPrinted(c.out, said);
        tell(slot, std::move(r));
    }
}

} // namespace

int runTests(const std::vector<TestCase>& tests, const std::vector<size_t>& chosen, const TestRun& run,
             const std::function<void(size_t, const TestResult&)>& done)
{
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
    struct Work { std::vector<size_t> slots; std::set<size_t> asked; bool alone = false; };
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
    std::deque<Work> beside, alone;
    for (Work& w : work) (w.alone ? alone : beside).push_back(std::move(w));

    auto leastLimit = [&](const Child& c) {
        int n = INT_MAX;
        for (size_t slot : c.slots) n = std::min(n, limitOf(tests[chosen[slot]], run));
        return n;
    };
    Watch watch;
    std::vector<std::unique_ptr<Child>> live;
    const bool web = !run.pages.empty();
    Pages pages;
    pages.dir = run.scratch;
    bool broken = false;   // no page can be opened, for a reason that is no test's
    if (web && !(beside.empty() && alone.empty())) {
        std::string why;
        if (!pages.start(run.pages, why)) {
            fprintf(stderr, "kama test: cannot start %s: %s\n", run.pages[0].c_str(), why.c_str());
            return -1;
        }
    }
    auto pass = [&](std::deque<Work>& todo, size_t jobs) {
        while (!todo.empty() || !live.empty()) {
            while (!todo.empty() && live.size() < jobs) {
                std::unique_ptr<Child> c(new Child);
                const Work w = std::move(todo.front());
                todo.pop_front();
                c->slots = w.slots;
                const size_t first = chosen[c->slots[0]];
                c->out = run.scratch + "/" + std::to_string(first) + ".out";
                c->say = run.scratch + "/" + std::to_string(first) + ".say";
                std::string word = "--kama-test=";
                for (size_t slot : c->slots)
                    word += (slot == c->slots[0] ? "" : ",") + std::string(w.asked.count(slot) ? "+" : "") + std::to_string(chosen[slot]);
                std::vector<std::string> argv = { run.program, word + ":" + (web ? "page" : pathWord(c->say)) };
                argv.insert(argv.end(), run.words.begin(), run.words.end());
                c->start = Clock::now();
                // A page's program begins once the browser is up and has compiled it, which is not the test's time.
                c->look = c->start + std::chrono::seconds(leastLimit(*c) + (web ? 60 : 0));
                std::string why;
                if (web ? pages.open({ argv.begin() + 1, argv.end() }, *c, why) : startChild(argv, run.dir, *c, why)) {
                    live.push_back(std::move(c));
                    continue;
                }
                for (size_t slot : c->slots) {
                    TestResult r;
                    r.why = "its process did not start: " + why;
                    finish(slot, r);
                }
            }
            if (live.empty()) continue;
            Clock::time_point soonest = Clock::time_point::max();
            for (auto& c : live) if (!c->timedOut) soonest = std::min(soonest, c->look);
            int ms = 1000;   // for one told to end, whose end wakes the wait
            if (soonest != Clock::time_point::max())
                ms = (int)std::max<long long>(0, std::min<long long>(60000,
                        std::chrono::duration_cast<std::chrono::milliseconds>(soonest - Clock::now()).count() + 1));
            if (web) waitForAny({}, std::min(ms, 10)); else waitForAny(live, ms);
            if (watch.stopped()) return;
            if (web && pages.gone()) { broken = true; return; }
            for (size_t i = 0; i < live.size();) {
                Child& c = *live[i];
                const size_t first = chosen[c.slots[0]];
                Ended e;
                if (web && !c.began)
                    if (FILE* f = openOutput(c.say)) {
                        fclose(f);
                        c.began = true;
                        c.start = Clock::now();
                        c.look = c.start + std::chrono::seconds(leastLimit(c));
                    }
                if (web ? pages.ended(c, e) : hasEnded(c, e)) {
                    const double s = std::chrono::duration<double>(Clock::now() - c.start).count();
                    const Heard heard = readReports(c.say, first, tests.size());
                    const std::unique_ptr<Child> over = std::move(live[i]);
                    live.erase(live.begin() + (long)i);
                    Work left;
                    judgeAll(tests, chosen, run, *over, heard, e, s, finish, left.slots);
                    removeOutput(over->out);
                    removeOutput(over->say);
                    for (size_t slot : left.slots) if (heard.tests.count(chosen[slot])) left.asked.insert(slot);
                    if (!left.slots.empty()) todo.push_front(std::move(left));
                    continue;
                }
                if (!c.timedOut && Clock::now() >= c.look) {
                    // A process of several tests has a limit for each, counted from when the program came to it. By the
                    // next look it can be at one with a shorter limit than this one's.
                    const Heard heard = readReports(c.say, first, tests.size());
                    const auto from = std::chrono::duration<double>(heard.tests.at(heard.now).from);
                    const Clock::time_point over = c.start + std::chrono::duration_cast<Clock::duration>(from)
                                                 + std::chrono::seconds(limitOf(tests[heard.now], run));
                    c.look = std::min(over, Clock::now() + std::chrono::seconds(leastLimit(c)));
                    if (Clock::now() >= over || (web && !c.began)) { c.timedOut = true; if (web) pages.stop(c); else endChild(c); }
                }
                ++i;
            }
        }
    };
    pass(beside, web ? 1 : (size_t)std::max(1, std::min(run.jobs, mostAtOnce())));
    if (!watch.stopped() && !broken) pass(alone, 1);
    if (web) pages.close();
    if (broken) {
        progress(false);
        const std::string said = readWhole(pages.runner.out);
        fwrite(said.data(), 1, said.size(), stderr);
        return -1;
    }
    if (web && watch.stopped()) { progress(false); return watch.stopped(); }
    if (const int s = watch.stopped()) {
        for (auto& c : live) endChild(*c);
        for (auto& c : live) { Ended e; while (!hasEnded(*c, e)) waitForAny(live, 50); removeOutput(c->out); removeOutput(c->say); }
        progress(false);
        return s;
    }
    return 0;
}
