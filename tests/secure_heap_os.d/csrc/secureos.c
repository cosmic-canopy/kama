// The C half of tests/secure_heap_os.d (KR-522): each OS's own answer about one page of this process.
#include "secureos.h"
int secure_os_sanitized(void) {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    return 1;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
    return 1;
#endif
#endif
    return 0;
}
#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
int secure_os_state(void* p) {
    PSAPI_WORKING_SET_EX_INFORMATION w;
    ZeroMemory(&w, sizeof w);
    w.VirtualAddress = p;
    if (!QueryWorkingSetEx(GetCurrentProcess(), &w, sizeof w) || !w.VirtualAttributes.Valid) return 0;
    return w.VirtualAttributes.Locked ? 1 : 0;   // WER's exclusions have no query
}
int secure_os_privileged(void) { return 0; }
int secure_os_lower(int hard) { (void)hard; return -1; }
#else
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/resource.h>
#if defined(__APPLE__)
#include <mach/mach.h>
// Mach's wired count for the region holding `p`: a page `mlock` holds is wired. XNU has no dump exclusion to ask about.
int secure_os_state(void* p) {
    vm_address_t at = (vm_address_t)p;
    vm_size_t size = 0;
    natural_t depth = 0;
    for (;;) {
        struct vm_region_submap_info_64 info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(mach_task_self(), &at, &size, &depth, (vm_region_recurse_info_t)&info, &count)
            != KERN_SUCCESS || at > (vm_address_t)p)
            return 0;
        if (info.is_submap) { depth++; continue; }
        return info.user_wired_count > 0 ? 1 : 0;
    }
}
#else
// The VmFlags line of the /proc/self/smaps entry whose range holds `p`: `lo` locked, `dd` kept out of core dumps.
static int hasFlag(const char* line, const char* flag) {
    const size_t n = strlen(flag);
    for (const char* s = strstr(line, flag); s; s = strstr(s + 1, flag))
        if (s[-1] == ' ' && (s[n] == ' ' || s[n] == '\n' || s[n] == 0)) return 1;
    return 0;
}
int secure_os_state(void* p) {
    FILE* f = fopen("/proc/self/smaps", "r");
    if (!f) return 0;
    char line[1024];
    int in = 0, state = 0;
    const unsigned long a = (unsigned long)p;
    while (fgets(line, sizeof line, f)) {
        unsigned long lo, hi;
        if (strncmp(line, "VmFlags:", 8) == 0) {
            if (in) { state = (hasFlag(line, "lo") ? 1 : 0) | (hasFlag(line, "dd") ? 2 : 0); break; }
        } else if (sscanf(line, "%lx-%lx ", &lo, &hi) == 2 && line[strspn(line, "0123456789abcdef")] == '-') {
            in = a >= lo && a < hi;
        }
    }
    fclose(f);
    return state;
}
#endif
#if defined(__linux__)
#include <linux/capability.h>
/* The limit binds every process without CAP_IPC_LOCK, root included: the kernel asks for the capability, not for uid 0,
   and a container's root runs without it (Docker's default set leaves it out). So this reads the effective set. */
int secure_os_privileged(void) {
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    unsigned long long eff = 0;
    int found = 0;
    while (!found && fgets(line, sizeof line, f)) found = sscanf(line, "CapEff: %llx", &eff) == 1;
    fclose(f);
    return found && ((eff >> CAP_IPC_LOCK) & 1);
}
#else
int secure_os_privileged(void) { return geteuid() == 0; }
#endif
int secure_os_lower(int hard) {
    struct rlimit r;
    if (getrlimit(RLIMIT_MEMLOCK, &r) != 0) return -1;
    r.rlim_cur = 0;
    if (hard) r.rlim_max = 0;
    return setrlimit(RLIMIT_MEMLOCK, &r);
}
#endif
