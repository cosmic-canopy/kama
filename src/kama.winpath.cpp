// kama.winpath.cpp — see kama.winpath.h for why this is its own translation unit.
#ifdef _WIN32
#include "kama.winpath.h"
#include <winsock2.h>   // before <windows.h>, which would otherwise bring the old winsock.h
#include <windows.h>
#include <map>
#include <cstdio>
#include <cstdlib>

// UTF-8 <-> UTF-16, the same two conversions include/kama_os.h makes (kama__wide / kama__utf8). Invalid
// UTF-8 yields an empty wide string and the caller falls back to handing the OS the bytes it was given —
// which is what happened before this file existed, not a new failure.
static std::wstring wide(const std::string& s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), &w[0], n);
    return w;
}

static std::string narrow(const std::wstring& w)
{
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

// GetFullPathNameW, sized in two calls. Empty on failure. Normalizes separators and collapses `.`/`..`;
// an input that already carries `\\?\` passes through untouched (measured — windows.md), which is why the
// callers strip that prefix BEFORE coming here.
static std::wstring fullW(const std::wstring& w)
{
    DWORD need = GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);       // required size, incl. the NUL
    if (need == 0) return std::wstring();
    std::wstring v((size_t)need, L'\0');
    DWORD got = GetFullPathNameW(w.c_str(), need, &v[0], nullptr);       // excludes the NUL on success
    if (got == 0 || got >= need) return std::wstring();
    v.resize(got);
    return v;
}

static bool isVerbatimBack(const std::string& p) { return p.size() >= 4 && p[0] == '\\' && p[1] == '\\' && p[2] == '?' && p[3] == '\\'; }
static bool isVerbatimFwd (const std::string& p) { return p.size() >= 4 && p[0] == '/'  && p[1] == '/'  && p[2] == '?' && p[3] == '/';  }

std::string kama_win_fullpath(const std::string& p)
{
    std::wstring w = wide(p);
    if (w.empty()) return std::string();
    return narrow(fullW(w));
}

// `X:\`, `X:/`, `\\` or `//`: the only spellings whose written length is their length once absolute.
static bool isAbsolute(const std::string& p)
{
    const unsigned char d = (unsigned char)(p.empty() ? 0 : p[0]) | 0x20;
    return (p.size() >= 3 && d >= 'a' && d <= 'z' && p[1] == ':' && (p[2] == '\\' || p[2] == '/'))
        || (p.size() >= 2 && (p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/'));
}

std::string kama_win_ospath(const std::string& p)
{
    const bool verbatim = isVerbatimBack(p) || isVerbatimFwd(p);
    // The 248 is MAX_PATH minus the 12 CreateDirectoryW reserves for an 8.3 name — the threshold Rust and
    // Go use, and the one kama_os.h uses, so a program and the compiler that built it agree on it. It is the
    // ABSOLUTE form's length (kama_os.h's kama__wpath says why), so only an absolute path is judged as written.
    const bool shortAsWritten = p.size() < 248 && !verbatim;
    if (shortAsWritten && isAbsolute(p)) return p;
    std::string q = p;
    if (verbatim) {
        q = q.substr(4);
        // `\\?\UNC\server\share\x` (either slash) is `\\server\share\x` in the ordinary spelling.
        if (q.size() >= 4 && (q[0] == 'U' || q[0] == 'u') && (q[1] == 'N' || q[1] == 'n') && (q[2] == 'C' || q[2] == 'c')
            && (q[3] == '\\' || q[3] == '/'))
            q = "\\\\" + q.substr(4);
    }
    std::wstring w = wide(q);
    if (w.empty()) return p;
    std::wstring v = fullW(w);
    if (v.empty()) return p;
    if (shortAsWritten && v.size() < 248) return p;   // relative, and short once absolute: as written
    if (v.size() >= 4 && v[0] == L'\\' && v[1] == L'\\' && v[2] == L'?' && v[3] == L'\\') return narrow(v);
    if (v.size() >= 2 && v[0] == L'\\' && v[1] == L'\\') v = L"\\\\?\\UNC\\" + v.substr(2);   // \\srv\share\x
    else                                                 v = L"\\\\?\\" + v;
    return narrow(v);
}

bool kama_win_listdir(const std::string& dir, std::vector<std::string>& names, std::string* kinds)
{
    std::string pat = kama_win_ospath(dir);
    if (!pat.empty() && pat.back() != '/' && pat.back() != '\\') pat += '\\';
    pat += '*';
    std::wstring w = wide(pat);
    if (w.empty()) return false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        const wchar_t* n = fd.cFileName;
        if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0))) continue;
        names.push_back(narrow(n));
        if (kinds) *kinds += fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? 'l' : fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? 'd' : 'f';
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return true;
}

uint64_t kama_win_changed(const std::string& path)
{
    HANDLE h = CreateFileW(wide(kama_win_ospath(path)).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    FILE_BASIC_INFO b;
    const bool ok = GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) != 0;
    CloseHandle(h);
    if (!ok) return 0;
    return (uint64_t)(b.ChangeTime.QuadPart > b.LastWriteTime.QuadPart ? b.ChangeTime.QuadPart : b.LastWriteTime.QuadPart);
}

// Can a narrow tool actually open `p`? Both ceilings at once: ASCII, because ld and ar ANSI-decode their
// argv, and short enough to need no `\\?\` prefix, because cmd carries the `-j` pool's redirections. That
// is kama_win_ospath's own question, asked of the absolute form, so a relative path past 260 once made
// absolute is shortened as a long one is. This is the question the shortening below has to answer — NOT
// "did GetShortPathNameW succeed", which is a different question, and asking that one is what put `???` on
// a linker command line (see kama_win_shortpath).
static bool toolSafe(const std::string& p)
{
    for (unsigned char c : p) if (c >= 0x80) return false;
    return kama_win_ospath(p) == p;
}

// The junctions toolShim has made, removed at exit. RemoveDirectoryW on a reparse point unlinks the
// junction and never touches what it points at, so this cannot reach a user's build output.
static std::vector<std::wstring>& shimLinks() { static std::vector<std::wstring> v; return v; }
static void removeShims()
{
    std::vector<std::wstring>& v = shimLinks();
    for (size_t i = 0; i < v.size(); ++i) RemoveDirectoryW(v[i].c_str());
    v.clear();
}

// An ASCII, short stand-in for directory `dir`, as a junction under TEMP — the answer when `dir` has no
// 8.3 alias to borrow. One per directory (cached, including the failure, so a hopeless TEMP is probed
// once), which is what makes the object list, the `-o` and the `-MF` of one build agree on a spelling.
//
// A junction, not a symlink: a symlink needs SeCreateSymbolicLinkPrivilege (Developer Mode or elevation)
// and an ordinary `kama build` cannot require one — the same reasoning kama_win_make_junction already
// records for the dependency link.
static std::string toolShim(const std::string& dir)
{
    static std::map<std::string, std::string> cache;
    std::map<std::string, std::string>::iterator it = cache.find(dir);
    if (it != cache.end()) return it->second;

    std::string shim;                                   // empty: no stand-in could be made
    wchar_t tmp[MAX_PATH + 1];
    DWORD n = GetTempPathW(MAX_PATH + 1, tmp);
    if (n && n <= MAX_PATH) {
        std::string base = narrow(std::wstring(tmp, (size_t)n));
        for (char& c : base) if (c == '\\') c = '/';
        while (!base.empty() && base[base.size() - 1] == '/') base.erase(base.size() - 1);
        // A stand-in is only a stand-in if it is itself safe; a non-ASCII or deep TEMP cannot help, and
        // the length is judged with the longest name this will mint rather than with `base` alone.
        char probe[64];
        snprintf(probe, sizeof probe, "/kama-tool-%lu-63", (unsigned long)GetCurrentProcessId());
        if (!base.empty() && toolSafe(base + probe)) {
            for (int i = 0; i < 64 && shim.empty(); ++i) {
                char name[64];
                snprintf(name, sizeof name, "/kama-tool-%lu-%d", (unsigned long)GetCurrentProcessId(), i);
                const std::string cand = base + name;
                if (GetFileAttributesW(wide(cand).c_str()) != INVALID_FILE_ATTRIBUTES) continue;
                if (!kama_win_make_junction(dir, cand)) continue;
                if (shimLinks().empty()) atexit(removeShims);
                shimLinks().push_back(wide(cand));
                shim = cand;
            }
        }
    }
    return cache[dir] = shim;
}

std::string kama_win_shortpath(const std::string& p)
{
    if (toolSafe(p)) return p;
    // Shorten the longest existing prefix; carry the remainder (a not-yet-created file, or nested dirs
    // a later step makes) verbatim behind it.
    std::string head = p, tail;
    for (;;) {
        std::wstring w = wide(kama_win_ospath(head));
        if (!w.empty()) {
            DWORD need = GetShortPathNameW(w.c_str(), nullptr, 0);
            if (need) {
                std::wstring s((size_t)need, L'\0');
                DWORD got = GetShortPathNameW(w.c_str(), &s[0], need);
                if (got && got < need) {
                    s.resize(got);
                    std::string out = narrow(s);
                    // kama_win_ospath may have added `\\?\` for a long input; the alias is short, so drop it
                    // the way absolutePath does, and hand back the driver's `/` spelling.
                    if      (out.rfind("\\\\?\\UNC\\", 0) == 0) out = "\\\\" + out.substr(8);
                    else if (out.rfind("\\\\?\\",      0) == 0) out = out.substr(4);
                    for (char& c : out) if (c == '\\') c = '/';
                    const std::string cand = tail.empty() ? out : out + "/" + tail;
                    // ⚠️ THE CALL SUCCEEDING DOES NOT MEAN THE PATH IS ANSWERED. GetShortPathNameW
                    // substitutes an alias for each component that HAS one and returns the LONG name for
                    // each that does not — it does not fail, and it reports nothing about which happened.
                    // 8dot3 creation is off by default on every NON-SYSTEM volume of a Windows Server,
                    // which is where the GitHub runner keeps its temp (`D:\a\_temp`), so a non-ASCII
                    // directory there came back unchanged and ld was handed `???-??????/out/app.exe`:
                    // "cannot open output file … Invalid argument". This file's own junction comment had
                    // already written the hazard down — "8dot3 creation can be disabled per volume, where
                    // the helper returns its input unchanged and the fix would silently not apply" — and
                    // the header called that case rare and accepted it. It is the default half the time.
                    // So: judge the RESULT, and fall through to a junction when it is still unopenable.
                    if (toolSafe(cand)) return cand[0] == '-' ? "./" + cand : cand;   // a relative `-OLD~1/…` reads as an option
                    break;                  // a shorter prefix cannot alias what this one would not
                }
            }
        }
        size_t cut = head.find_last_of("/\\");
        if (cut == std::string::npos || cut == 0) break;         // nothing shorter exists
        tail = tail.empty() ? head.substr(cut + 1) : head.substr(cut + 1) + "/" + tail;
        head = head.substr(0, cut);
        if (head.size() == 2 && head[1] == ':') break;           // down to the drive with no alias found
    }

    // No alias worth having. Stand in the longest existing DIRECTORY with a junction and spell the rest
    // behind it. `p` still comes back if even that cannot be done, which is exactly the old behaviour.
    {
        DWORD a = GetFileAttributesW(wide(kama_win_ospath(p)).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
            const std::string shim = toolShim(p);
            return shim.empty() ? p : shim;
        }
    }
    std::string dir = p, rest;
    for (;;) {
        size_t cut = dir.find_last_of("/\\");
        if (cut == std::string::npos || cut == 0) return p;
        rest = rest.empty() ? dir.substr(cut + 1) : dir.substr(cut + 1) + "/" + rest;
        dir = dir.substr(0, cut);
        if (dir.size() == 2 && dir[1] == ':') return p;
        DWORD a = GetFileAttributesW(wide(kama_win_ospath(dir)).c_str());
        if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const std::string shim = toolShim(dir);
        if (shim.empty()) return p;
        const std::string cand = shim + "/" + rest;
        // A non-ASCII FILENAME is not this function's to fix — the driver links under an ASCII stand-in
        // and renames (see `linkOut`) — so say so by handing `p` back rather than a path that still bites.
        return toolSafe(cand) ? cand : p;
    }
}

// A directory JUNCTION, made with the filesystem call rather than `cmd /c mklink /J`.
//
// ⚠️ WHY NOT mklink. The installer shelled out to cmd, and cmd is MAX_PATH-bound: a path dependency
// under a 265-character project failed with `The system cannot find the path specified.` / `kama
// install: cannot link dependency`, while the byte-identical project at a short path linked fine
// (measured 2026-09-11). `osp()`'s `\\?\` prefix reaches the CRT/Win32 FILE-CALL edge and can do
// nothing for a command line handed to a shell, so the long-path work never covered this call.
//
// A junction — not a directory symlink — because a symlink needs SeCreateSymbolicLinkPrivilege
// (Developer Mode or elevation), which an ordinary `kama pkg install` cannot require. That is a
// pre-existing decision this keeps; see docs/platforms/windows.md.
//
// ⚠️ Not the 8.3 alias either, which is how `ld`/`ar` are fed (kama_win_shortpath). Two reasons it is
// wrong here: a junction STORES its target, so the reparse point would permanently contain
// `C:\MSYS64~1\…` and every later "which package owns this path?" comparison would see the alias; and
// 8dot3 creation can be disabled per volume, where the helper returns its input unchanged and the fix
// would silently not apply. DeviceIoControl has neither problem, and spawns no process at all.
//
// The substitute name is an NT-namespace path (`\??\C:\…`), which is what the reparse point wants;
// the print name is the display form Explorer and `dir` show.
bool kama_win_make_junction(const std::string& target, const std::string& linkPath)
{
    // mingw-w64 declares neither the struct nor (reliably) the control code, so spell both here. The
    // layout is the documented MOUNT_POINT form of REPARSE_DATA_BUFFER.
    struct MountPointReparse {
        DWORD ReparseTag;
        WORD  ReparseDataLength;
        WORD  Reserved;
        WORD  SubstituteNameOffset;
        WORD  SubstituteNameLength;
        WORD  PrintNameOffset;
        WORD  PrintNameLength;
        WCHAR PathBuffer[1];
    };
    const DWORD kTagMountPoint = 0xA0000003;
    const DWORD kFsctlSetReparsePoint = 0x000900A4;
    const size_t kHeader = 16;                       // everything before PathBuffer

    // The target must be absolute with a drive, in `\`-separated form and free of `\\?\` — the NT
    // prefix we add is `\??\`, a different namespace, and doubling them names nothing.
    std::wstring wt = fullW(wide(target));
    if (wt.empty()) return false;
    if (wt.size() >= 4 && wt[0] == L'\\' && wt[1] == L'\\' && wt[2] == L'?' && wt[3] == L'\\') wt = wt.substr(4);
    while (!wt.empty() && wt[wt.size() - 1] == L'\\') wt.resize(wt.size() - 1);   // no trailing sep
    if (wt.empty()) return false;

    const std::wstring subst = L"\\??\\" + wt;
    const std::wstring print = wt;

    // Replace whatever is there. RemoveDirectoryW on a junction removes the LINK, never the target's
    // contents; on a real non-empty directory it fails, which is the outcome we want.
    const std::wstring wlink = wide(kama_win_ospath(linkPath));
    if (wlink.empty()) return false;
    RemoveDirectoryW(wlink.c_str());

    // A junction is an empty directory carrying a reparse point, so the directory comes first.
    if (!CreateDirectoryW(wlink.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;

    HANDLE h = CreateFileW(wlink.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) { RemoveDirectoryW(wlink.c_str()); return false; }

    const size_t names = (subst.size() + 1 + print.size() + 1) * sizeof(WCHAR);
    std::vector<char> buf(kHeader + names, 0);
    MountPointReparse* r = reinterpret_cast<MountPointReparse*>(&buf[0]);
    r->ReparseTag = kTagMountPoint;
    r->Reserved = 0;
    r->ReparseDataLength = (WORD)(8 + names);        // counts from SubstituteNameOffset onward
    r->SubstituteNameOffset = 0;
    r->SubstituteNameLength = (WORD)(subst.size() * sizeof(WCHAR));
    r->PrintNameOffset = (WORD)((subst.size() + 1) * sizeof(WCHAR));
    r->PrintNameLength = (WORD)(print.size() * sizeof(WCHAR));
    memcpy(r->PathBuffer, subst.c_str(), (subst.size() + 1) * sizeof(WCHAR));
    memcpy((char*)r->PathBuffer + r->PrintNameOffset, print.c_str(), (print.size() + 1) * sizeof(WCHAR));

    DWORD ret = 0;
    const BOOL ok = DeviceIoControl(h, kFsctlSetReparsePoint, &buf[0], (DWORD)buf.size(),
                                    nullptr, 0, &ret, nullptr);
    CloseHandle(h);
    if (!ok) { RemoveDirectoryW(wlink.c_str()); return false; }   // leave no empty dir behind
    return true;
}

bool kama_win_is_reparse(const std::string& p)
{
    const DWORD a = GetFileAttributesW(wide(kama_win_ospath(p)).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::string kama_win_junction_target(const std::string& linkPath)
{
    // The same MOUNT_POINT layout kama_win_make_junction writes, read back with FSCTL_GET_REPARSE_POINT.
    struct MountPointReparse {
        DWORD ReparseTag;
        WORD  ReparseDataLength;
        WORD  Reserved;
        WORD  SubstituteNameOffset;
        WORD  SubstituteNameLength;
        WORD  PrintNameOffset;
        WORD  PrintNameLength;
        WCHAR PathBuffer[1];
    };
    const DWORD kTagMountPoint = 0xA0000003;
    const DWORD kFsctlGetReparsePoint = 0x000900A8;
    const std::wstring wlink = wide(kama_win_ospath(linkPath));
    if (wlink.empty()) return std::string();
    HANDLE h = CreateFileW(wlink.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::string();
    std::vector<char> buf(16 * 1024, 0);              // MAXIMUM_REPARSE_DATA_BUFFER_SIZE
    DWORD got = 0;
    const BOOL ok = DeviceIoControl(h, kFsctlGetReparsePoint, nullptr, 0, &buf[0], (DWORD)buf.size(), &got, nullptr);
    CloseHandle(h);
    const MountPointReparse* r = reinterpret_cast<const MountPointReparse*>(&buf[0]);
    if (!ok || r->ReparseTag != kTagMountPoint) return std::string();
    // The print name is the display form; a junction made elsewhere may leave it empty, and then the
    // substitute name is the target, minus its NT `\??\` prefix.
    const char* names = reinterpret_cast<const char*>(r->PathBuffer);
    std::wstring t = r->PrintNameLength
        ? std::wstring(reinterpret_cast<const WCHAR*>(names + r->PrintNameOffset), r->PrintNameLength / sizeof(WCHAR))
        : std::wstring(reinterpret_cast<const WCHAR*>(names + r->SubstituteNameOffset), r->SubstituteNameLength / sizeof(WCHAR));
    if (t.size() >= 4 && t.compare(0, 4, L"\\??\\") == 0) t = t.substr(4);
    return narrow(t);
}

intptr_t kama_win_spawn_shell(const std::string& line)
{
    std::wstring w = wide(line);
    if (w.empty()) return -1;
    std::vector<wchar_t> buf(w.begin(), w.end());   // CreateProcessW may write into lpCommandLine
    buf.push_back(0);
    STARTUPINFOW si; ZeroMemory(&si, sizeof si); si.cb = sizeof si;
    PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof pi);
    // Handles are inherited so cmd's own complaints reach the same stderr the .bat's did; the compiler's
    // streams are redirected by the line itself, beside the object it produces.
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) return -1;
    CloseHandle(pi.hThread);
    return (intptr_t)pi.hProcess;
}

int kama_win_wait(intptr_t h)
{
    HANDLE ph = (HANDLE)h;
    DWORD code = 1;
    if (WaitForSingleObject(ph, INFINITE) != WAIT_OBJECT_0 || !GetExitCodeProcess(ph, &code)) code = 1;
    CloseHandle(ph);
    return (int)code;
}

bool kama_win_end_children_with_me()
{
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    ZeroMemory(&li, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)
        || !AssignProcessToJobObject(job, GetCurrentProcess())) {
        CloseHandle(job);
        return false;
    }
    return true;   // the handle stays open for the process's life; the system closes it at exit, ending the job
}

bool kama_win_spawn_piped(const std::string& line, intptr_t& proc, intptr_t& toChild, intptr_t& fromChild)
{
    std::wstring w = wide(line);
    if (w.empty()) return false;
    std::vector<wchar_t> buf(w.begin(), w.end());
    buf.push_back(0);
    // The child's ends are inherited; ours are not, so the shell sees its stdin end when we close ours.
    SECURITY_ATTRIBUTES sa = { sizeof sa, nullptr, TRUE };
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr;
    if (!CreatePipe(&inRead, &inWrite, &sa, 0)) return false;
    if (!CreatePipe(&outRead, &outWrite, &sa, 0)) { CloseHandle(inRead); CloseHandle(inWrite); return false; }
    SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si; ZeroMemory(&si, sizeof si); si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inRead; si.hStdOutput = outWrite; si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof pi);
    const BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
    CloseHandle(inRead); CloseHandle(outWrite);
    if (!ok) { CloseHandle(inWrite); CloseHandle(outRead); return false; }
    CloseHandle(pi.hThread);
    proc = (intptr_t)pi.hProcess; toChild = (intptr_t)inWrite; fromChild = (intptr_t)outRead;
    return true;
}

long kama_win_pipe_read(intptr_t h, char* buf, size_t n)
{
    DWORD got = 0;
    return ReadFile((HANDLE)h, buf, (DWORD)n, &got, nullptr) ? (long)got : 0;
}

bool kama_win_pipe_write(intptr_t h, const char* s, size_t n)
{
    while (n) {
        DWORD put = 0;
        if (!WriteFile((HANDLE)h, s, (DWORD)n, &put, nullptr) || put == 0) return false;
        s += put; n -= put;
    }
    return true;
}

void kama_win_pipe_close(intptr_t h) { if (h != -1) CloseHandle((HANDLE)h); }

intptr_t kama_win_tcp_local(int port)
{
    static bool started = false;
    if (!started) { WSADATA d; if (WSAStartup(MAKEWORD(2, 2), &d) != 0) return -1; started = true; }
    SOCKET s = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) return -1;
    sockaddr_in a; ZeroMemory(&a, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((u_short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (sockaddr*)&a, sizeof a) != 0) { closesocket(s); return -1; }
    return (intptr_t)s;
}

void kama_win_sock_timeout(intptr_t s, int ms)
{
    DWORD t = (DWORD)ms;
    setsockopt((SOCKET)s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof t);
}

long kama_win_sock_read(intptr_t s, char* buf, size_t n)
{
    const int got = recv((SOCKET)s, buf, (int)n, 0);
    return got > 0 ? got : 0;
}

bool kama_win_sock_write(intptr_t s, const char* p, size_t n)
{
    while (n) {
        const int put = send((SOCKET)s, p, (int)n, 0);
        if (put <= 0) return false;
        p += put; n -= (size_t)put;
    }
    return true;
}

void kama_win_sock_close(intptr_t s) { if (s != -1) closesocket((SOCKET)s); }

intptr_t kama_win_lock_open(const std::string& path)
{
    std::wstring w = wide(path);
    if (w.empty()) return -1;
    // Shared for reading, writing and deleting: the lock is the byte range below, never the open itself, so a kama that
    // waits can open the file and a `rm -rf out` is not refused by it.
    HANDLE h = CreateFileW(w.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return h == INVALID_HANDLE_VALUE ? -1 : (intptr_t)h;
}

bool kama_win_lock(intptr_t h, bool wait)
{
    OVERLAPPED o; ZeroMemory(&o, sizeof o);
    return LockFileEx((HANDLE)h, LOCKFILE_EXCLUSIVE_LOCK | (wait ? 0 : LOCKFILE_FAIL_IMMEDIATELY), 0, 1, 0, &o) != 0;
}

void kama_win_lock_close(intptr_t h) { if (h != -1) CloseHandle((HANDLE)h); }
#endif
