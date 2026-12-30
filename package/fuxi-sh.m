// SPDX-License-Identifier: MIT
// Xiaomi 13 (fuxi) iOS 27 interactive/non-interactive diagnostic shell & live log toolkit.
// Stock iOS 27 rootfs has no /bin/sh, ls, ps, dmesg, or log command; Dropbear invokes
// /usr/libexec/fuxi-sh for interactive sessions and `ssh root@ip "<cmd>"` (-c).
// Compiles cleanly on both host macOS and arm64e-apple-ios27.0 (iphoneos SDK).

#import <Foundation/Foundation.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <mach/mach_time.h>
#include <math.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/attr.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if __APPLE__
#include <sys/clonefile.h>
#include "ShaderCacheKeep.h"
#endif

// Resolve IOKit symbols at runtime via dlopen so fuxi-sh compiles and links
// cleanly against iPhoneOS SDKs that omit public IOKit.framework TBDs.
typedef mach_port_t fx_io_object_t;
typedef fx_io_object_t fx_io_registry_entry_t;
typedef fx_io_object_t fx_io_iterator_t;
#define FX_IO_REG_PLANE_SERVICE "IOService"
#define FX_IO_REG_PLANE_DT      "IODeviceTree"
#define FX_IO_ITER_RECURSE      0x00000001u

typedef struct {
    fx_io_registry_entry_t (*GetRootEntry)(mach_port_t mainPort);
    kern_return_t (*CreateIterator)(fx_io_registry_entry_t entry, const char plane[128], uint32_t options, fx_io_iterator_t *iterator);
    fx_io_object_t (*IteratorNext)(fx_io_iterator_t iterator);
    kern_return_t (*ObjectRelease)(fx_io_object_t object);
    kern_return_t (*GetName)(fx_io_registry_entry_t entry, char name[128]);
    kern_return_t (*GetClass)(fx_io_object_t object, char className[128]);
    kern_return_t (*CreateCFProperties)(fx_io_registry_entry_t entry, CFMutableDictionaryRef *properties, CFAllocatorRef allocator, uint32_t options);
} fx_iokit_api;

static bool loadIOKit(fx_iokit_api *api) {
    static bool loaded = false;
    static fx_iokit_api cached = {0};
    if (!loaded) {
        void *h = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = RTLD_DEFAULT;
        cached.GetRootEntry = (fx_io_registry_entry_t (*)(mach_port_t))dlsym(h, "IORegistryGetRootEntry");
        cached.CreateIterator = (kern_return_t (*)(fx_io_registry_entry_t, const char[128], uint32_t, fx_io_iterator_t *))dlsym(h, "IORegistryEntryCreateIterator");
        cached.IteratorNext = (fx_io_object_t (*)(fx_io_iterator_t))dlsym(h, "IOIteratorNext");
        cached.ObjectRelease = (kern_return_t (*)(fx_io_object_t))dlsym(h, "IOObjectRelease");
        cached.GetName = (kern_return_t (*)(fx_io_registry_entry_t, char[128]))dlsym(h, "IORegistryEntryGetName");
        cached.GetClass = (kern_return_t (*)(fx_io_object_t, char[128]))dlsym(h, "IOObjectGetClass");
        cached.CreateCFProperties = (kern_return_t (*)(fx_io_registry_entry_t, CFMutableDictionaryRef *, CFAllocatorRef, uint32_t))dlsym(h, "IORegistryEntryCreateCFProperties");
        loaded = true;
    }
    *api = cached;
    return cached.GetRootEntry && cached.CreateIterator && cached.IteratorNext &&
           cached.ObjectRelease && cached.GetName && cached.GetClass && cached.CreateCFProperties;
}

// Minimal proc_pidinfo layout (matching Darwin sys/proc_info.h PROC_PIDTASKINFO).
#define FX_PROC_PIDTASKINFO 4
struct fx_proc_taskinfo {
    uint64_t pti_virtual_size;
    uint64_t pti_resident_size;
    uint64_t pti_total_user;
    uint64_t pti_total_system;
    uint64_t pti_threads_user;
    uint64_t pti_threads_system;
    int32_t  pti_policy;
    int32_t  pti_faults;
    int32_t  pti_pageins;
    int32_t  pti_cow_faults;
    int32_t  pti_messages_sent;
    int32_t  pti_messages_received;
    int32_t  pti_syscalls_mach;
    int32_t  pti_syscalls_unix;
    int32_t  pti_csw;
    int32_t  pti_threadnum;
    int32_t  pti_numrunning;
    int32_t  pti_priority;
};
typedef int (*fx_proc_pidinfo_fn)(int pid, int flavor, uint64_t arg, void *buffer, int buffersize);

// LoggingSupport os_activity_stream layout (mirrors package/fuxi-logdump.m).
typedef struct fx_stream_entry {
    uint32_t type;
    int32_t  pid;
    uint64_t proc_id;
    uint64_t word16;
    uint64_t word24;
    uint64_t word32;
    uint64_t word40;
    uint64_t word48;
    uint64_t word56;
    uint8_t  rest[];
} fx_stream_entry;
typedef bool (^fx_stream_block)(fx_stream_entry *entry, int error);

static volatile sig_atomic_t gStopFlag = 0;
static volatile sig_atomic_t gStopSig = 0;
static volatile sig_atomic_t gStreamError = 0;
static int gLastStatus = 0;
static int gShouldExit = 0;
static int gExitCode = 0;

static void onSignal(int sig) {
    gStopSig = sig;
    gStopFlag = 1;
}

static bool plausiblePtr(uint64_t p) {
    return p >= 0x100000000ULL && p < 0x1000000000ULL;
}

static const char *streamImagePath(const fx_stream_entry *e, size_t *messageOffset) {
    static const size_t offsets[] = {28, 20, 40, 32};
    for (unsigned i = 0; i < 4; ++i) {
        uint64_t p = 0;
        memcpy(&p, (const uint8_t *)e + offsets[i], 8);
        if (plausiblePtr(p) && *(const char *)(uintptr_t)p == '/') {
            *messageOffset = offsets[i] + 24;
            return (const char *)(uintptr_t)p;
        }
    }
    return NULL;
}

static bool containsInsensitive(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return true;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

static int parseIntArg(const char *s, int fallback) {
    if (!s || !*s) return fallback;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0') return fallback;
    if (v < INT_MIN) return INT_MIN;
    if (v > INT_MAX) return INT_MAX;
    return (int)v;
}

// ---------------------------------------------------------------------------
// Builtin: help
// ---------------------------------------------------------------------------
static int cmdHelp(int argc, char **argv) {
    (void)argc; (void)argv;
    puts(
        "fuxi-sh built-in commands:\n"
        "  dmesg [-n N]                Dump kern.msgbuf (last N lines if -n)\n"
        "  logstream [-d] [-t S] [flt] Live os_activity_stream (-d INFO/DEBUG, -t timeout)\n"
        "  ps                          List processes (PID, PPID, THR, RSS, CPU, NAME)\n"
        "  sysctl [-w] <key[=val]...> Read or write int sysctl value(s) via sysctlbyname\n"
        "  openapp [--no-unlock] <bid> Launch iOS app (wakes/unlocks via FBS by default)\n"
        "  tap <x> <y> [hold_ms]       Inject touch tap (pixels or 0..1 normalized coords)\n"
        "  swipe <x1> <y1> <x2> <y2> [ms] [step_ms] Inject touch drag/swipe gesture\n"
        "  display                     Print CADisplay mode/refresh attributes\n"
        "  screenshot [path|-]         Capture LCD via CARenderServerRenderDisplay (PPM P6)\n"
        "  reboot-fastboot             Mark SDAM48=0x02 and reset into fastboot\n"
        "  sleep <seconds>             Sleep for N seconds\n"
        "  bootlog                     Boot job: 40 s of log if /private/var/db/dropbear/bootlog exists\n"
        "  shadercache restore|save    Boot job: keep iconservicesagent's GPU shader cache across boots\n"
        "  ioreg [-t] [-p] [filter]    Walk IOService (-t IODeviceTree, -p props)\n"
        "  kill [-SIG] <pid...>        Send signal (default SIGTERM) to PIDs\n"
        "  killall [-SIG] <name>       Send signal to processes matching name\n"
        "  ls [-la] [path...]          List directory entries\n"
        "  cat [file...]               Print file(s) or stdin\n"
        "  head [-n N] [file...]       First N lines (default 20)\n"
        "  tail [-n N] [file...]       Last N lines (default 20)\n"
        "  grep [-inv] <pat> [file...] Substring search\n"
        "  find [dir] [substr]         Recursive path search\n"
        "  stat <path...>              File metadata\n"
        "  rm [-rf] <path...>          Remove files/directories\n"
        "  mkdir [-p] <path...>        Create directories\n"
        "  cp <src> <dst>              Copy file\n"
        "  mv <src> <dst>              Rename/move file\n"
        "  chmod <octal> <path...>     Change mode\n"
        "  hexdump <file> [off] [len]  Hex + ASCII dump\n"
        "  pwd | cd [dir] | echo [-n] | env | export K=V | id | uname [-a]\n"
        "  uptime | df [path] | help | exit [code]\n"
        "Supports quotes, ';', '&&', '||', '|', '>', '>>', and external exec."
    );
    return 0;
}

// ---------------------------------------------------------------------------
// Builtin: dmesg
// ---------------------------------------------------------------------------
static int cmdDmesg(int argc, char **argv) {
    int lastLines = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            lastLines = parseIntArg(argv[++i], 0);
        } else if (strncmp(argv[i], "-n", 2) == 0 && argv[i][2]) {
            lastLines = parseIntArg(argv[i] + 2, 0);
        }
    }
    size_t sz = 0;
    if (sysctlbyname("kern.msgbuf", NULL, &sz, NULL, 0) != 0 || sz == 0) {
        fprintf(stderr, "dmesg: sysctl kern.msgbuf failed: %s\n", strerror(errno));
        return 1;
    }
    size_t alloc = sz + 16384;
    char *buf = (char *)calloc(1, alloc);
    if (!buf) return 1;
    size_t got = alloc - 1;
    if (sysctlbyname("kern.msgbuf", buf, &got, NULL, 0) != 0) {
        fprintf(stderr, "dmesg: read kern.msgbuf failed: %s\n", strerror(errno));
        free(buf);
        return 1;
    }
    // Strip embedded NULs (msgbuf ring padding) into a contiguous view.
    size_t w = 0;
    for (size_t r = 0; r < got; ++r) {
        if (buf[r] != '\0') buf[w++] = buf[r];
    }
    buf[w] = '\0';

    const char *start = buf;
    if (lastLines > 0 && w > 0) {
        int lines = 0;
        size_t pos = w;
        if (pos > 0 && buf[pos - 1] == '\n') pos--;
        while (pos > 0) {
            pos--;
            if (buf[pos] == '\n') {
                lines++;
                if (lines >= lastLines) {
                    start = buf + pos + 1;
                    break;
                }
            }
        }
    }
    fwrite(start, 1, w - (size_t)(start - buf), stdout);
    if (w > 0 && buf[w - 1] != '\n') putchar('\n');
    fflush(stdout);
    int rc = ferror(stdout) ? 1 : 0;
    free(buf);
    return rc;
}

// ---------------------------------------------------------------------------
// Builtin: logstream
// ---------------------------------------------------------------------------
static bool parsePositiveSeconds(const char *s, double *out) {
    if (!s || !*s) return false;
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0' || !isfinite(v) || v <= 0.0) {
        return false;
    }
    *out = v;
    return true;
}

static int cmdLogstream(int argc, char **argv) {
    uint32_t flags = 0;
    double timeoutSec = 0.0;
    bool processOnly = false;
    int firstFilter = 1;
    while (firstFilter < argc && argv[firstFilter][0] == '-') {
        const char *arg = argv[firstFilter];
        if (strcmp(arg, "-d") == 0 || strcmp(arg, "-a") == 0) {
            flags = 0x100u | 0x20u; // OS_ACTIVITY_STREAM_INFO | OS_ACTIVITY_STREAM_DEBUG
            firstFilter++;
        } else if (strcmp(arg, "-p") == 0 || strcmp(arg, "--process-only") == 0) {
            processOnly = true;
            firstFilter++;
        } else if (strcmp(arg, "-t") == 0 || strcmp(arg, "--timeout") == 0) {
            if (firstFilter + 1 >= argc || !parsePositiveSeconds(argv[firstFilter + 1], &timeoutSec)) {
                fprintf(stderr, "logstream: invalid timeout '%s'\n",
                        firstFilter + 1 < argc ? argv[firstFilter + 1] : "");
                return 2;
            }
            firstFilter += 2;
        } else if (strncmp(arg, "-t", 2) == 0 && arg[2] != '\0') {
            if (!parsePositiveSeconds(arg + 2, &timeoutSec)) {
                fprintf(stderr, "logstream: invalid timeout '%s'\n", arg + 2);
                return 2;
            }
            firstFilter++;
        } else if (strncmp(arg, "--timeout=", 10) == 0) {
            if (!parsePositiveSeconds(arg + 10, &timeoutSec)) {
                fprintf(stderr, "logstream: invalid timeout '%s'\n", arg + 10);
                return 2;
            }
            firstFilter++;
        } else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            fprintf(stderr, "usage: logstream [-d] [-p] [-t seconds] [--] [filter...]\n");
            return 0;
        } else if (strcmp(arg, "--") == 0) {
            firstFilter++;
            break;
        } else {
            break;
        }
    }
    int filterCount = argc - firstFilter;
    char **filters = argv + firstFilter;

    struct stat outSt;
    bool outStatOk = (fstat(STDOUT_FILENO, &outSt) == 0);
    if (!outStatOk) {
        gShouldExit = 1;
        gExitCode = 128 + SIGPIPE;
        return gExitCode;
    }
    bool isPipeOrSock = S_ISFIFO(outSt.st_mode) || S_ISSOCK(outSt.st_mode);
    bool isTty = (isatty(STDOUT_FILENO) == 1);
    bool watchStdout = isPipeOrSock || isTty;
    bool isRegFile = S_ISREG(outSt.st_mode);
    pid_t origPpid = getppid();

    if (watchStdout) {
        struct pollfd pfd = { .fd = STDOUT_FILENO, .events = POLLHUP | POLLERR, .revents = 0 };
        int pr = poll(&pfd, 1, 0);
        if (pr > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) {
            gShouldExit = 1;
            gExitCode = 128 + SIGPIPE;
            return gExitCode;
        }
    }

    void *ls = dlopen("/System/Library/PrivateFrameworks/LoggingSupport.framework/LoggingSupport", RTLD_NOW);
    if (!ls) {
        fprintf(stderr, "logstream: dlopen LoggingSupport failed: %s\n", dlerror());
        return 1;
    }
    void *(*forPid)(pid_t, uint32_t, fx_stream_block) =
        (void *(*)(pid_t, uint32_t, fx_stream_block))dlsym(ls, "os_activity_stream_for_pid");
    void (*resume)(void *) = (void (*)(void *))dlsym(ls, "os_activity_stream_resume");
    void (*cancel)(void *) = (void (*)(void *))dlsym(ls, "os_activity_stream_cancel");
    char *(*formatted)(void *) = (char *(*)(void *))dlsym(ls, "os_log_copy_formatted_message");
    if (!forPid || !resume || !formatted) {
        fprintf(stderr, "logstream: missing LoggingSupport symbols\n");
        return 1;
    }

    // Copy filter strings into ARC-owned NSData buffers so any late callback
    // during teardown cannot read freed argv/token memory.
    NSMutableArray<NSData *> *copiedFilters =
        [NSMutableArray arrayWithCapacity:(NSUInteger)(filterCount > 0 ? filterCount : 0)];
    for (int i = 0; i < filterCount; ++i) {
        [copiedFilters addObject:[NSData dataWithBytes:filters[i] length:strlen(filters[i]) + 1]];
    }
    NSArray<NSData *> *filterList = [copiedFilters copy];

    __atomic_store_n(&gStopFlag, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gStopSig, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gStreamError, 0, __ATOMIC_RELEASE);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    struct sigaction oldInt, oldTerm, oldHup, oldPipe;
    sigaction(SIGINT, &sa, &oldInt);
    sigaction(SIGTERM, &sa, &oldTerm);
    sigaction(SIGHUP, &sa, &oldHup);
    sigaction(SIGPIPE, &sa, &oldPipe);

    setvbuf(stdout, NULL, _IOLBF, 0);
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    void *stream = forPid(-1, flags, ^bool(fx_stream_entry *entry, int error) {
        if (__atomic_load_n(&gStopFlag, __ATOMIC_ACQUIRE)) return false;
        if (error != 0) {
            if (!entry) {
                __atomic_store_n(&gStreamError, error, __ATOMIC_RELEASE);
                __atomic_store_n(&gStopFlag, 1, __ATOMIC_RELEASE);
                return false;
            }
            return true;
        }
        if (!entry) return true;
        if (entry->type != 0x400 && entry->type != 0x480) return true;
        size_t msgOff = 0;
        const char *path = streamImagePath(entry, &msgOff);
        if (!path) return true;
        const char *name = strrchr(path, '/');
        name = name ? name + 1 : path;
        bool match = (filterCount == 0);
        for (int i = 0; i < filterCount && !match; ++i) {
            const char *flt = (const char *)filterList[i].bytes;
            if (containsInsensitive(name, flt) || containsInsensitive(path, flt)) match = true;
        }
        if (processOnly && !match) return true;
        char *text = formatted((uint8_t *)entry + msgOff);
        if (!text) return true;
        if (!match) {
            for (int i = 0; i < filterCount && !match; ++i) {
                const char *flt = (const char *)filterList[i].bytes;
                if (containsInsensitive(text, flt)) match = true;
            }
        }
        bool stop = false;
        if (match) {
            struct timespec tn;
            clock_gettime(CLOCK_MONOTONIC, &tn);
            double dt = (double)(tn.tv_sec - t0.tv_sec) + (double)(tn.tv_nsec - t0.tv_nsec) / 1e9;
            if (fprintf(stdout, "%9.3f %s[%d] %s\n", dt, name, entry->pid, text) < 0 ||
                fflush(stdout) != 0 ||
                ferror(stdout)) {
                stop = true;
                __atomic_store_n(&gStopFlag, 1, __ATOMIC_RELEASE);
            }
        }
        free(text);
        return !stop && !__atomic_load_n(&gStopFlag, __ATOMIC_ACQUIRE);
    });
    if (!stream) {
        fprintf(stderr, "logstream: os_activity_stream_for_pid failed\n");
        sigaction(SIGINT, &oldInt, NULL);
        sigaction(SIGTERM, &oldTerm, NULL);
        sigaction(SIGHUP, &oldHup, NULL);
        sigaction(SIGPIPE, &oldPipe, NULL);
        return 1;
    }
    if (timeoutSec > 0.0) {
        fprintf(stderr, "logstream: streaming (flags=0x%x, filters=%d, timeout=%gs)... Ctrl-C to stop\n",
                flags, filterCount, timeoutSec);
    } else {
        fprintf(stderr, "logstream: streaming (flags=0x%x, filters=%d)... Ctrl-C to stop\n",
                flags, filterCount);
    }
    fflush(stderr);
    resume(stream);

    bool timedOut = false;
    bool stdoutClosed = false;
    bool orphaned = false;

    while (!__atomic_load_n(&gStopFlag, __ATOMIC_ACQUIRE)) {
        if (ferror(stdout)) {
            stdoutClosed = true;
            __atomic_store_n(&gStopFlag, 1, __ATOMIC_RELEASE);
            break;
        }
        if (!isRegFile && origPpid > 1 && getppid() == 1) {
            orphaned = true;
            __atomic_store_n(&gStopFlag, 1, __ATOMIC_RELEASE);
            break;
        }
        int waitMs = 100;
        if (timeoutSec > 0.0) {
            struct timespec tn;
            clock_gettime(CLOCK_MONOTONIC, &tn);
            double elapsed = (double)(tn.tv_sec - t0.tv_sec) + (double)(tn.tv_nsec - t0.tv_nsec) / 1e9;
            double rem = timeoutSec - elapsed;
            if (rem <= 0.0) {
                timedOut = true;
                __atomic_store_n(&gStopFlag, 1, __ATOMIC_RELEASE);
                break;
            }
            int remMs = (int)(rem * 1000.0);
            if (remMs < 1) remMs = 1;
            if (remMs < waitMs) waitMs = remMs;
        }
        if (watchStdout) {
            struct pollfd pfd = { .fd = STDOUT_FILENO, .events = POLLHUP | POLLERR, .revents = 0 };
            int pr = poll(&pfd, 1, waitMs);
            if (pr > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) {
                stdoutClosed = true;
                __atomic_store_n(&gStopFlag, 1, __ATOMIC_RELEASE);
                break;
            }
            if (pr < 0 && errno != EINTR) {
                stdoutClosed = true;
                __atomic_store_n(&gStopFlag, 1, __ATOMIC_RELEASE);
                break;
            }
        } else {
            poll(NULL, 0, waitMs);
        }
    }

    if (ferror(stdout)) stdoutClosed = true;
    if (cancel) cancel(stream);
    sigaction(SIGINT, &oldInt, NULL);
    sigaction(SIGTERM, &oldTerm, NULL);
    sigaction(SIGHUP, &oldHup, NULL);
    sigaction(SIGPIPE, &oldPipe, NULL);

    sig_atomic_t stopSig = __atomic_load_n(&gStopSig, __ATOMIC_ACQUIRE);
    sig_atomic_t streamErr = __atomic_load_n(&gStreamError, __ATOMIC_ACQUIRE);

    if (stopSig == SIGPIPE || stdoutClosed) {
        gShouldExit = 1;
        gExitCode = 128 + SIGPIPE;
        return gExitCode;
    }
    if (stopSig == SIGHUP || orphaned) {
        gShouldExit = 1;
        gExitCode = 128 + SIGHUP;
        return gExitCode;
    }
    if (streamErr != 0 && !timedOut) {
        fprintf(stderr, "logstream: stream ended with error %d (%s)\n",
                (int)streamErr, strerror((int)streamErr));
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Builtin: ps
// ---------------------------------------------------------------------------
static int cmpKinfoPid(const void *a, const void *b) {
    const struct kinfo_proc *pa = (const struct kinfo_proc *)a;
    const struct kinfo_proc *pb = (const struct kinfo_proc *)b;
    if (pa->kp_proc.p_pid < pb->kp_proc.p_pid) return -1;
    if (pa->kp_proc.p_pid > pb->kp_proc.p_pid) return 1;
    return 0;
}

static int cmdPs(int argc, char **argv) {
    (void)argc; (void)argv;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0) {
        fprintf(stderr, "ps: sysctl size failed: %s\n", strerror(errno));
        return 1;
    }
    sz += sz / 4 + 4096;
    struct kinfo_proc *procs = (struct kinfo_proc *)malloc(sz);
    if (!procs) return 1;
    if (sysctl(mib, 4, procs, &sz, NULL, 0) != 0) {
        fprintf(stderr, "ps: sysctl read failed: %s\n", strerror(errno));
        free(procs);
        return 1;
    }
    size_t count = sz / sizeof(struct kinfo_proc);
    qsort(procs, count, sizeof(struct kinfo_proc), cmpKinfoPid);

    fx_proc_pidinfo_fn pidinfoFn = (fx_proc_pidinfo_fn)dlsym(RTLD_DEFAULT, "proc_pidinfo");
    mach_timebase_info_data_t tb = {0, 0};
    mach_timebase_info(&tb);
    printf("%6s %6s %4s %7s %9s %s\n", "PID", "PPID", "THR", "RSS_MB", "CPU_MS", "NAME");
    for (size_t i = 0; i < count; ++i) {
        pid_t pid = procs[i].kp_proc.p_pid;
        pid_t ppid = procs[i].kp_eproc.e_ppid;
        int thr = -1;
        double rssMb = 0.0;
        uint64_t cpuMs = 0;
        if (pidinfoFn && pid > 0) {
            struct fx_proc_taskinfo ti;
            memset(&ti, 0, sizeof(ti));
            int got = pidinfoFn((int)pid, FX_PROC_PIDTASKINFO, 0, &ti, (int)sizeof(ti));
            if (got == (int)sizeof(ti)) {
                thr = ti.pti_threadnum;
                rssMb = (double)ti.pti_resident_size / (1024.0 * 1024.0);
                // proc_taskinfo reports Mach absolute time ticks; convert to milliseconds
                // via mach_timebase_info (e.g. 24 MHz => 125/3 ns/tick, 19.2 MHz => 625/12 ns/tick).
                uint64_t totalMach = ti.pti_total_user + ti.pti_total_system;
                if (tb.denom > 0) {
                    cpuMs = (uint64_t)(((__uint128_t)totalMach * tb.numer) / tb.denom / 1000000ULL);
                } else {
                    cpuMs = totalMach / 1000000ULL;
                }
            }
        }
        char comm[sizeof(procs[i].kp_proc.p_comm) + 1];
        memcpy(comm, procs[i].kp_proc.p_comm, sizeof(procs[i].kp_proc.p_comm));
        comm[sizeof(procs[i].kp_proc.p_comm)] = '\0';
        if (thr >= 0) {
            printf("%6d %6d %4d %7.1f %9llu %s\n", pid, ppid, thr, rssMb, (unsigned long long)cpuMs, comm);
        } else {
            printf("%6d %6d %4s %7s %9s %s\n", pid, ppid, "-", "-", "-", comm);
        }
    }
    free(procs);
    return 0;
}

// ---------------------------------------------------------------------------
// Builtin: sysctl
// ---------------------------------------------------------------------------
static int cmdSysctl(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: sysctl [-w] <key[=val]...>\n");
        return 1;
    }
    bool writeMode = false;
    int start = 1;
    if (strcmp(argv[1], "-w") == 0) {
        writeMode = true;
        start = 2;
        if (start >= argc) {
            fprintf(stderr, "usage: sysctl -w <key=int...>\n");
            return 1;
        }
    }
    int rc = 0;
    for (int i = start; i < argc; ++i) {
        const char *arg = argv[i];
        const char *eq = strchr(arg, '=');
        if (writeMode || eq) {
            if (!eq || eq == arg || !eq[1]) {
                fprintf(stderr, "sysctl: invalid write syntax '%s' (expected key=int)\n", arg);
                rc = 1;
                continue;
            }
            char keyBuf[256];
            size_t klen = (size_t)(eq - arg);
            if (klen >= sizeof(keyBuf)) {
                fprintf(stderr, "sysctl: key too long\n");
                rc = 1;
                continue;
            }
            memcpy(keyBuf, arg, klen);
            keyBuf[klen] = '\0';
            char *endp = NULL;
            long val = strtol(eq + 1, &endp, 0);
            if (!endp || *endp != '\0') {
                fprintf(stderr, "sysctl: invalid integer '%s'\n", eq + 1);
                rc = 1;
                continue;
            }
            int32_t iv = (int32_t)val;
            if (sysctlbyname(keyBuf, NULL, NULL, &iv, sizeof(iv)) != 0) {
                fprintf(stderr, "sysctl: write %s=%d failed: %s\n", keyBuf, iv, strerror(errno));
                rc = 1;
                continue;
            }
            printf("%s: -> %d\n", keyBuf, iv);
            continue;
        }
        const char *key = arg;
        size_t sz = 0;
        if (sysctlbyname(key, NULL, &sz, NULL, 0) != 0) {
            fprintf(stderr, "sysctl: %s: %s\n", key, strerror(errno));
            rc = 1;
            continue;
        }
        if (sz == 0) {
            printf("%s: (empty)\n", key);
            continue;
        }
        size_t alloc = sz + 2;
        unsigned char *buf = (unsigned char *)calloc(1, alloc);
        if (!buf) return 1;
        size_t got = sz;
        if (sysctlbyname(key, buf, &got, NULL, 0) != 0) {
            fprintf(stderr, "sysctl: %s: %s\n", key, strerror(errno));
            free(buf);
            rc = 1;
            continue;
        }
        bool isPrintableStr = (got >= 1 && buf[got - 1] == '\0');
        if (isPrintableStr) {
            for (size_t k = 0; k + 1 < got; ++k) {
                unsigned char c = buf[k];
                if (c < 0x20 && c != '\n' && c != '\t' && c != '\r') {
                    isPrintableStr = false;
                    break;
                }
            }
        }
        if (isPrintableStr) {
            printf("%s: %s\n", key, (const char *)buf);
        } else if (got == 4) {
            int32_t v = 0;
            memcpy(&v, buf, 4);
            printf("%s: %d (0x%08x)\n", key, v, (uint32_t)v);
        } else if (got == 8) {
            int64_t v = 0;
            memcpy(&v, buf, 8);
            printf("%s: %lld (0x%016llx)\n", key, (long long)v, (unsigned long long)v);
        } else {
            printf("%s: [%zu bytes]", key, got);
            size_t show = got < 64 ? got : 64;
            for (size_t k = 0; k < show; ++k) printf(" %02x", buf[k]);
            if (got > show) printf(" ...");
            putchar('\n');
        }
        free(buf);
    }
    return rc;
}

// ---------------------------------------------------------------------------
// Builtin: ioreg
// ---------------------------------------------------------------------------
static void ioregWalk(const fx_iokit_api *io, fx_io_registry_entry_t entry, const char *plane,
                      const char *filter, bool showProps, int depth) {
    if (depth > 32 || ferror(stdout)) return;
    char name[128] = {0};
    char cls[128] = {0};
    io->GetName(entry, name);
    io->GetClass(entry, cls);
    bool match = !filter || !*filter ||
                 containsInsensitive(name, filter) ||
                 containsInsensitive(cls, filter);
    if (match) {
        if (!filter || !*filter) {
            for (int i = 0; i < depth; ++i) fputs("  ", stdout);
        }
        printf("+-o %s  <class %s>\n", name[0] ? name : "(unnamed)", cls[0] ? cls : "?");
        if (showProps) {
            CFMutableDictionaryRef props = NULL;
            if (io->CreateCFProperties(entry, &props, kCFAllocatorDefault, 0) == 0 && props) {
                @autoreleasepool {
                    NSDictionary *dict = CFBridgingRelease(props);
                    for (id k in [[dict allKeys] sortedArrayUsingSelector:@selector(compare:)]) {
                        id v = dict[k];
                        NSString *desc = [NSString stringWithFormat:@"%@", v];
                        desc = [desc stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
                        if ((!filter || !*filter) && desc.length > 512) {
                            desc = [[desc substringToIndex:509] stringByAppendingString:@"..."];
                        } else if (desc.length > 8192) {
                            desc = [[desc substringToIndex:8189] stringByAppendingString:@"..."];
                        }
                        if (!filter || !*filter) {
                            for (int i = 0; i < depth + 1; ++i) fputs("  ", stdout);
                        } else {
                            fputs("    ", stdout);
                        }
                        printf("\"%s\" = %s\n", [k description].UTF8String, desc.UTF8String);
                    }
                }
            }
        }
    }
    fx_io_iterator_t iter = 0;
    if (io->CreateIterator(entry, plane, 0, &iter) == 0 && iter) {
        fx_io_object_t child;
        while ((child = io->IteratorNext(iter)) != 0) {
            ioregWalk(io, child, plane, filter, showProps, depth + 1);
            io->ObjectRelease(child);
        }
        io->ObjectRelease(iter);
    }
}

static int cmdIoreg(int argc, char **argv) {
    fx_iokit_api io = {0};
    if (!loadIOKit(&io)) {
        fprintf(stderr, "ioreg: unable to load IOKit symbols\n");
        return 1;
    }
    const char *plane = FX_IO_REG_PLANE_SERVICE;
    const char *filter = NULL;
    bool showProps = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-t") == 0) plane = FX_IO_REG_PLANE_DT;
        else if (strcmp(argv[i], "-p") == 0) showProps = true;
        else if (strcmp(argv[i], "-l") == 0) showProps = true;
        else filter = argv[i];
    }
    if (filter && !showProps) {
        // When filtering for a specific node, show its properties by default.
        showProps = true;
    }
    fx_io_registry_entry_t root = io.GetRootEntry(MACH_PORT_NULL);
    if (!root) {
        fprintf(stderr, "ioreg: IORegistryGetRootEntry failed\n");
        return 1;
    }
    ioregWalk(&io, root, plane, filter, showProps, 0);
    io.ObjectRelease(root);
    return 0;
}

// ---------------------------------------------------------------------------
// Builtins: kill / killall
// ---------------------------------------------------------------------------
static int parseSignal(const char *arg) {
    const char *s = arg + 1;
    if (strcmp(s, "KILL") == 0 || strcmp(s, "9") == 0) return SIGKILL;
    if (strcmp(s, "TERM") == 0 || strcmp(s, "15") == 0) return SIGTERM;
    if (strcmp(s, "HUP") == 0 || strcmp(s, "1") == 0) return SIGHUP;
    if (strcmp(s, "INT") == 0 || strcmp(s, "2") == 0) return SIGINT;
    if (strcmp(s, "STOP") == 0) return SIGSTOP;
    if (strcmp(s, "CONT") == 0) return SIGCONT;
    if (strcmp(s, "USR1") == 0) return SIGUSR1;
    if (strcmp(s, "USR2") == 0) return SIGUSR2;
    int v = parseIntArg(s, -1);
    return (v >= 0 && v < 64) ? v : -1;
}

static int cmdKill(int argc, char **argv) {
    int sig = SIGTERM;
    int i = 1;
    if (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        int s = parseSignal(argv[i]);
        if (s < 0) {
            fprintf(stderr, "kill: invalid signal %s\n", argv[i]);
            return 1;
        }
        sig = s;
        i++;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: kill [-9|-15|-SIG] <pid...>\n");
        return 1;
    }
    int rc = 0;
    for (; i < argc; ++i) {
        int pid = parseIntArg(argv[i], -1);
        if (pid <= 0) {
            fprintf(stderr, "kill: invalid pid %s\n", argv[i]);
            rc = 1;
            continue;
        }
        if (kill((pid_t)pid, sig) != 0) {
            fprintf(stderr, "kill(%d, %d): %s\n", pid, sig, strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static int cmdKillall(int argc, char **argv) {
    int sig = SIGTERM;
    int i = 1;
    if (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        int s = parseSignal(argv[i]);
        if (s < 0) {
            fprintf(stderr, "killall: invalid signal %s\n", argv[i]);
            return 1;
        }
        sig = s;
        i++;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: killall [-9|-15|-SIG] <name>\n");
        return 1;
    }
    const char *target = argv[i];
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0) return 1;
    sz += sz / 4 + 4096;
    struct kinfo_proc *procs = (struct kinfo_proc *)malloc(sz);
    if (!procs) return 1;
    if (sysctl(mib, 4, procs, &sz, NULL, 0) != 0) { free(procs); return 1; }
    size_t count = sz / sizeof(struct kinfo_proc);
    int killed = 0;
    for (size_t k = 0; k < count; ++k) {
        pid_t pid = procs[k].kp_proc.p_pid;
        if (pid <= 1 || pid == getpid()) continue;
        char comm[sizeof(procs[k].kp_proc.p_comm) + 1];
        memcpy(comm, procs[k].kp_proc.p_comm, sizeof(procs[k].kp_proc.p_comm));
        comm[sizeof(procs[k].kp_proc.p_comm)] = '\0';
        if (strcmp(comm, target) == 0) {
            if (kill(pid, sig) == 0) {
                printf("killed %s[%d]\n", comm, pid);
                killed++;
            } else {
                fprintf(stderr, "kill(%d): %s\n", pid, strerror(errno));
            }
        }
    }
    free(procs);
    if (!killed) {
        fprintf(stderr, "killall: no matching process '%s'\n", target);
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Builtin: bootlog (launchd job org.unixnu.fuxi.bootlog)
// ---------------------------------------------------------------------------
// SSH opens about 18 s after boot, too late for the first messages of a service. If the request file exists, remove it and write
// 40 s of log to kBootlogOut. The file holds the process filters; without words it means "lsd installd". Without the file: nothing.
static const char *const kBootlogRequest = "/private/var/db/dropbear/bootlog";
static const char *const kBootlogOut = "/private/var/tmp/fuxi-boot.log";

static int cmdBootlog(int argc, char **argv) {
    (void)argc; (void)argv;
    FILE *f = fopen(kBootlogRequest, "r");
    if (!f) return 0;
    char words[256] = {0};
    size_t got = fread(words, 1, sizeof(words) - 1, f);
    words[got] = '\0';
    fclose(f);
    if (unlink(kBootlogRequest) != 0) return 1; // one boot per request, never a log on every boot
    char *args[14] = {"logstream", "-d", "-p", "-t", "40"};
    int n = 5;
    char *save = NULL;
    for (char *w = strtok_r(words, " \t\r\n", &save); w && n < 13; w = strtok_r(NULL, " \t\r\n", &save)) args[n++] = w;
    if (n == 5) { args[n++] = "lsd"; args[n++] = "installd"; }
    (void)unlink(kBootlogOut);
    if (!freopen(kBootlogOut, "w", stdout)) return 1;
    (void)fchmod(STDOUT_FILENO, 0600);
    int rc = 1;
    for (int attempt = 0; attempt < 50; ++attempt) { // the log service may not accept a stream yet
        rc = cmdLogstream(n, args);
        if (rc != 1) break;
        usleep(200000);
    }
    fflush(stdout);
    return rc;
}

// ---------------------------------------------------------------------------
// Builtin: shadercache restore|save (launchd job org.unixnu.fuxi.shadercache)
// ---------------------------------------------------------------------------
#if __APPLE__
static int cloneTree(const char *from, const char *to) { return clonefile(from, to, CLONE_NOFOLLOW); }

static int cmdShadercache(int argc, char **argv) {
    static const char *const names[] = {"air-v3-276", "pso-v1-276"};
    static const char kStore[] = "/private/var/db/fuxi-shadercache"; // root only: the agent reads what is put back
    const uid_t agent = 276;                                         // _iconservices
    const bool save = argc == 2 && strcmp(argv[1], "save") == 0;
    if (!save && (argc != 2 || strcmp(argv[1], "restore") != 0)) {
        fprintf(stderr, "usage: shadercache restore|save\n");
        return 2;
    }
    struct stat st;
    if (mkdir(kStore, 0700) != 0 && errno != EEXIST) return 1;
    if (lstat(kStore, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0) return 1;
    int rc = 0;
    // iOS may still empty /var/tmp when the job starts, so restore looks again for 6 s. The agent needs its cache at about 30 s.
    for (int turn = 0; turn < (save ? 1 : 12); ++turn) {
        if (turn) usleep(500000);
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
            char saved[PATH_MAX], live[PATH_MAX];
            snprintf(saved, sizeof(saved), "%s/%s", kStore, names[i]);
            snprintf(live, sizeof(live), "/private/var/tmp/%s", names[i]);
            const int r = save ? fuxi_cache_save(live, saved, agent, cloneTree) : fuxi_cache_restore(saved, live, agent, cloneTree);
            if (r) printf("shadercache %s %s: %d errno=%d\n", argv[1], names[i], r, r < 0 ? errno : 0);
            if (r < 0) rc = 1;
        }
    }
    return rc;
}
#endif

// ---------------------------------------------------------------------------
// Filesystem builtins
// ---------------------------------------------------------------------------
static void formatMode(mode_t m, char out[11]) {
    out[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' :
             S_ISBLK(m) ? 'b' : S_ISFIFO(m) ? 'p' : S_ISSOCK(m) ? 's' : '-';
    out[1] = (m & S_IRUSR) ? 'r' : '-';
    out[2] = (m & S_IWUSR) ? 'w' : '-';
    out[3] = (m & S_IXUSR) ? 'x' : '-';
    out[4] = (m & S_IRGRP) ? 'r' : '-';
    out[5] = (m & S_IWGRP) ? 'w' : '-';
    out[6] = (m & S_IXGRP) ? 'x' : '-';
    out[7] = (m & S_IROTH) ? 'r' : '-';
    out[8] = (m & S_IWOTH) ? 'w' : '-';
    out[9] = (m & S_IXOTH) ? 'x' : '-';
    out[10] = '\0';
}

static void printLsEntry(const char *fullPath, const char *name, bool longFmt) {
    if (!longFmt) {
        puts(name);
        return;
    }
    struct stat st;
    if (lstat(fullPath, &st) != 0) {
        printf("? %s (%s)\n", name, strerror(errno));
        return;
    }
    char mode[11];
    formatMode(st.st_mode, mode);
    char tbuf[32];
    struct tm tm;
    localtime_r(&st.st_mtime, &tm);
    strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M", &tm);
    if (S_ISLNK(st.st_mode)) {
        char target[PATH_MAX];
        ssize_t n = readlink(fullPath, target, sizeof(target) - 1);
        if (n >= 0) {
            target[n] = '\0';
            printf("%s %3u %5u %5u %10lld %s %s -> %s\n",
                   mode, (unsigned)st.st_nlink, st.st_uid, st.st_gid,
                   (long long)st.st_size, tbuf, name, target);
            return;
        }
    }
    printf("%s %3u %5u %5u %10lld %s %s\n",
           mode, (unsigned)st.st_nlink, st.st_uid, st.st_gid,
           (long long)st.st_size, tbuf, name);
}

static int cmpStrPtr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int cmdLs(int argc, char **argv) {
    bool showAll = false, longFmt = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        for (const char *p = argv[i] + 1; *p; ++p) {
            if (*p == 'a') showAll = true;
            else if (*p == 'l') longFmt = true;
        }
        i++;
    }
    const char *defaultPath = ".";
    char *const *paths = (i < argc) ? (argv + i) : (char *const *)&defaultPath;
    int npaths = (i < argc) ? (argc - i) : 1;
    int rc = 0;
    for (int p = 0; p < npaths; ++p) {
        const char *path = paths[p];
        struct stat st;
        if (lstat(path, &st) != 0) {
            fprintf(stderr, "ls: %s: %s\n", path, strerror(errno));
            rc = 1;
            continue;
        }
        if (!S_ISDIR(st.st_mode)) {
            printLsEntry(path, path, longFmt);
            continue;
        }
        if (npaths > 1) printf("%s:\n", path);
        DIR *d = opendir(path);
        if (!d) {
            fprintf(stderr, "ls: %s: %s\n", path, strerror(errno));
            rc = 1;
            continue;
        }
        char **names = NULL;
        size_t cap = 0, cnt = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!showAll && de->d_name[0] == '.') continue;
            if (cnt == cap) {
                cap = cap ? cap * 2 : 64;
                names = (char **)realloc(names, cap * sizeof(char *));
            }
            names[cnt++] = strdup(de->d_name);
        }
        closedir(d);
        if (cnt > 1) qsort(names, cnt, sizeof(char *), cmpStrPtr);
        for (size_t k = 0; k < cnt; ++k) {
            char full[PATH_MAX];
            snprintf(full, sizeof(full), "%s/%s", path, names[k]);
            printLsEntry(full, names[k], longFmt);
            free(names[k]);
        }
        free(names);
    }
    return rc;
}

static int cmdCat(int argc, char **argv) {
    char buf[16384];
    if (argc < 2) {
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0) {
            fwrite(buf, 1, n, stdout);
            if (ferror(stdout)) return 1;
        }
        return 0;
    }
    int rc = 0;
    for (int i = 1; i < argc; ++i) {
        FILE *f = (strcmp(argv[i], "-") == 0) ? stdin : fopen(argv[i], "rb");
        if (!f) {
            fprintf(stderr, "cat: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            fwrite(buf, 1, n, stdout);
            if (ferror(stdout)) { rc = 1; break; }
        }
        if (f != stdin) fclose(f);
        if (ferror(stdout)) break;
    }
    return rc;
}

static int cmdHead(int argc, char **argv) {
    int n = 20, i = 1;
    if (i < argc && strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
        n = parseIntArg(argv[i + 1], 20);
        i += 2;
    } else if (i < argc && strncmp(argv[i], "-n", 2) == 0 && argv[i][2]) {
        n = parseIntArg(argv[i] + 2, 20);
        i++;
    }
    if (n < 0) n = 0;
    char *line = NULL;
    size_t cap = 0;
    int rc = 0;
    int files = argc - i;
    for (int k = 0; k < (files ? files : 1); ++k) {
        FILE *f = files ? fopen(argv[i + k], "r") : stdin;
        if (!f) {
            fprintf(stderr, "head: %s: %s\n", argv[i + k], strerror(errno));
            rc = 1;
            continue;
        }
        int seen = 0;
        ssize_t len;
        while (seen < n && (len = getline(&line, &cap, f)) > 0) {
            fwrite(line, 1, (size_t)len, stdout);
            if (ferror(stdout)) { rc = 1; break; }
            seen++;
        }
        if (f != stdin) fclose(f);
        if (ferror(stdout)) break;
    }
    free(line);
    return rc;
}

static int cmdTail(int argc, char **argv) {
    int n = 20, i = 1;
    if (i < argc && strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
        n = parseIntArg(argv[i + 1], 20);
        i += 2;
    } else if (i < argc && strncmp(argv[i], "-n", 2) == 0 && argv[i][2]) {
        n = parseIntArg(argv[i] + 2, 20);
        i++;
    }
    if (n <= 0) return 0;
    char **ring = (char **)calloc((size_t)n, sizeof(char *));
    if (!ring) return 1;
    int rc = 0;
    int files = argc - i;
    for (int k = 0; k < (files ? files : 1); ++k) {
        FILE *f = files ? fopen(argv[i + k], "r") : stdin;
        if (!f) {
            fprintf(stderr, "tail: %s: %s\n", argv[i + k], strerror(errno));
            rc = 1;
            continue;
        }
        char *line = NULL;
        size_t cap = 0;
        size_t total = 0;
        while (getline(&line, &cap, f) > 0) {
            size_t slot = total % (size_t)n;
            free(ring[slot]);
            ring[slot] = strdup(line);
            total++;
        }
        free(line);
        if (f != stdin) fclose(f);
        size_t count = total < (size_t)n ? total : (size_t)n;
        size_t start = total < (size_t)n ? 0 : (total % (size_t)n);
        for (size_t j = 0; j < count; ++j) {
            size_t slot = (start + j) % (size_t)n;
            if (ring[slot]) {
                if (!ferror(stdout)) fputs(ring[slot], stdout);
                free(ring[slot]);
                ring[slot] = NULL;
            }
        }
        if (ferror(stdout)) { rc = 1; break; }
    }
    free(ring);
    return rc;
}

static int cmdGrep(int argc, char **argv) {
    bool ignoreCase = false, showLineNum = false, invert = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        for (const char *p = argv[i] + 1; *p; ++p) {
            if (*p == 'i') ignoreCase = true;
            else if (*p == 'n') showLineNum = true;
            else if (*p == 'v') invert = true;
        }
        i++;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: grep [-inv] <pattern> [file...]\n");
        return 2;
    }
    const char *pat = argv[i++];
    int files = argc - i;
    int matches = 0;
    char *line = NULL;
    size_t cap = 0;
    for (int k = 0; k < (files ? files : 1); ++k) {
        const char *fname = files ? argv[i + k] : NULL;
        FILE *f = fname ? fopen(fname, "r") : stdin;
        if (!f) {
            fprintf(stderr, "grep: %s: %s\n", fname, strerror(errno));
            continue;
        }
        size_t lno = 0;
        ssize_t len;
        while ((len = getline(&line, &cap, f)) > 0) {
            lno++;
            bool hit = ignoreCase ? containsInsensitive(line, pat) : (strstr(line, pat) != NULL);
            if (invert) hit = !hit;
            if (hit) {
                matches++;
                if (files > 1) printf("%s:", fname);
                if (showLineNum) printf("%zu:", lno);
                fwrite(line, 1, (size_t)len, stdout);
                if (ferror(stdout)) break;
            }
        }
        if (f != stdin) fclose(f);
        if (ferror(stdout)) break;
    }
    free(line);
    return matches > 0 ? 0 : 1;
}

static void findWalk(const char *dir, const char *substr, int depth) {
    if (depth > 32 || ferror(stdout)) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && !ferror(stdout)) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[PATH_MAX];
        if (strcmp(dir, "/") == 0) snprintf(full, sizeof(full), "/%s", de->d_name);
        else snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        if (!substr || containsInsensitive(full, substr)) puts(full);
        struct stat st;
        if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            findWalk(full, substr, depth + 1);
        }
    }
    closedir(d);
}

static int cmdFind(int argc, char **argv) {
    const char *dir = argc >= 2 ? argv[1] : ".";
    const char *substr = argc >= 3 ? argv[2] : NULL;
    if (!substr || containsInsensitive(dir, substr)) puts(dir);
    findWalk(dir, substr, 0);
    return 0;
}

static int cmdStat(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: stat <path...>\n"); return 1; }
    int rc = 0;
    for (int i = 1; i < argc; ++i) {
        struct stat st;
        if (lstat(argv[i], &st) != 0) {
            fprintf(stderr, "stat: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        char mode[11];
        formatMode(st.st_mode, mode);
        printf("  File: %s\n  Size: %lld  Mode: %s (%04o)  Uid: %u  Gid: %u  Links: %u  Mtime: %ld\n",
               argv[i], (long long)st.st_size, mode, (unsigned)(st.st_mode & 07777),
               st.st_uid, st.st_gid, (unsigned)st.st_nlink, (long)st.st_mtime);
        // Volume identity as LaunchServices can see it: a bundle whose volume looks new after a boot loses its registration.
        struct statfs fs;
        if (statfs(argv[i], &fs) != 0) continue;
        struct attrlist want;
        memset(&want, 0, sizeof(want));
        want.bitmapcount = ATTR_BIT_MAP_COUNT;
        want.volattr = ATTR_VOL_INFO | ATTR_VOL_UUID;
        struct { uint32_t length; unsigned char uuid[16]; } __attribute__((aligned(4), packed)) vol;
        memset(&vol, 0, sizeof(vol));
        char uuid[33] = "none";
        if (getattrlist(fs.f_mntonname, &want, &vol, sizeof(vol), 0) == 0) {
            for (int k = 0; k < 16; ++k) snprintf(uuid + 2 * k, 3, "%02x", vol.uuid[k]);
        }
        printf("  Dev: %#x  Ino: %llu  Birth: %ld  Fs: %s  Fsid: %#x/%#x  Flags: %#x  Vol: %s  On: %s\n",
               (unsigned)st.st_dev, (unsigned long long)st.st_ino, (long)st.st_birthtime, fs.f_fstypename,
               (unsigned)fs.f_fsid.val[0], (unsigned)fs.f_fsid.val[1], (unsigned)fs.f_flags, uuid, fs.f_mntonname);
    }
    return rc;
}

static int rmRecursive(const char *path, bool force) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (force && errno == ENOENT) return 0;
        fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) {
            fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
            return 1;
        }
        int rc = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char child[PATH_MAX];
            snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
            rc |= rmRecursive(child, force);
        }
        closedir(d);
        if (rmdir(path) != 0) {
            fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
            return 1;
        }
        return rc;
    }
    if (unlink(path) != 0) {
        if (force && errno == ENOENT) return 0;
        fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    return 0;
}

static int cmdRm(int argc, char **argv) {
    bool rec = false, force = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        for (const char *p = argv[i] + 1; *p; ++p) {
            if (*p == 'r' || *p == 'R') rec = true;
            else if (*p == 'f') force = true;
        }
        i++;
    }
    if (i >= argc) { fprintf(stderr, "usage: rm [-rf] <path...>\n"); return 1; }
    int rc = 0;
    for (; i < argc; ++i) {
        if (rec) {
            rc |= rmRecursive(argv[i], force);
        } else if (unlink(argv[i]) != 0) {
            if (!(force && errno == ENOENT)) {
                fprintf(stderr, "rm: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
            }
        }
    }
    return rc;
}

// On the read-only root mkdir() of a directory that exists fails with EROFS, not EEXIST.
static int makeDir(const char *path) {
    if (mkdir(path, 0755) == 0) return 0;
    const int err = errno;
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    errno = err;
    return -1;
}

static int mkdirP(const char *path) {
    char tmp[PATH_MAX];
    if (strlcpy(tmp, path, sizeof(tmp)) >= sizeof(tmp)) return -1;
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (makeDir(tmp) != 0) return -1;
            *p = '/';
        }
    }
    return makeDir(tmp);
}

static int cmdMkdir(int argc, char **argv) {
    bool parents = false;
    int i = 1;
    while (i < argc && strcmp(argv[i], "-p") == 0) { parents = true; i++; }
    if (i >= argc) { fprintf(stderr, "usage: mkdir [-p] <path...>\n"); return 1; }
    int rc = 0;
    for (; i < argc; ++i) {
        int r = parents ? mkdirP(argv[i]) : mkdir(argv[i], 0755);
        if (r != 0) {
            fprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static int cmdCp(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: cp <src> <dst>\n"); return 1; }
    int in = open(argv[1], O_RDONLY);
    if (in < 0) { fprintf(stderr, "cp: %s: %s\n", argv[1], strerror(errno)); return 1; }
    struct stat st;
    fstat(in, &st);
    int out = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (out < 0) {
        fprintf(stderr, "cp: %s: %s\n", argv[2], strerror(errno));
        close(in);
        return 1;
    }
    char buf[32768];
    ssize_t n;
    int rc = 0;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) { fprintf(stderr, "cp: write failed: %s\n", strerror(errno)); rc = 1; break; }
            off += w;
        }
        if (rc) break;
    }
    close(in);
    close(out);
    return rc;
}

static int cmdMv(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: mv <src> <dst>\n"); return 1; }
    if (rename(argv[1], argv[2]) != 0) {
        fprintf(stderr, "mv: %s -> %s: %s\n", argv[1], argv[2], strerror(errno));
        return 1;
    }
    return 0;
}

static int cmdChmod(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: chmod <octal> <path...>\n"); return 1; }
    char *end = NULL;
    long mode = strtol(argv[1], &end, 8);
    if (end == argv[1] || *end != '\0' || mode < 0 || mode > 07777) {
        fprintf(stderr, "chmod: invalid octal mode '%s'\n", argv[1]);
        return 1;
    }
    int rc = 0;
    for (int i = 2; i < argc; ++i) {
        if (chmod(argv[i], (mode_t)mode) != 0) {
            fprintf(stderr, "chmod: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static int cmdHexdump(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: hexdump <file> [offset] [len]\n"); return 1; }
    unsigned long long off = (argc >= 3) ? strtoull(argv[2], NULL, 0) : 0ULL;
    unsigned long long len = (argc >= 4) ? strtoull(argv[3], NULL, 0) : 256ULL;
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) { fprintf(stderr, "hexdump: %s: %s\n", argv[1], strerror(errno)); return 1; }
    if (lseek(fd, (off_t)off, SEEK_SET) < 0) {
        fprintf(stderr, "hexdump: seek failed: %s\n", strerror(errno));
        close(fd);
        return 1;
    }
    unsigned char buf[16];
    unsigned long long done = 0;
    while (done < len) {
        size_t want = (size_t)((len - done) < 16 ? (len - done) : 16);
        ssize_t n = read(fd, buf, want);
        if (n <= 0) break;
        printf("%08llx  ", off + done);
        for (int i = 0; i < 16; ++i) {
            if (i == 8) putchar(' ');
            if (i < n) printf("%02x ", buf[i]);
            else fputs("   ", stdout);
        }
        fputs(" |", stdout);
        for (int i = 0; i < n; ++i) {
            putchar((buf[i] >= 0x20 && buf[i] <= 0x7e) ? buf[i] : '.');
        }
        puts("|");
        if (ferror(stdout)) break;
        done += (unsigned long long)n;
    }
    close(fd);
    return 0;
}

static int cmdPwd(int argc, char **argv) {
    (void)argc; (void)argv;
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) { fprintf(stderr, "pwd: %s\n", strerror(errno)); return 1; }
    puts(cwd);
    return 0;
}

static int cmdCd(int argc, char **argv) {
    const char *dir = (argc >= 2) ? argv[1] : getenv("HOME");
    if (!dir || !*dir) dir = "/";
    if (chdir(dir) != 0) { fprintf(stderr, "cd: %s: %s\n", dir, strerror(errno)); return 1; }
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd))) setenv("PWD", cwd, 1);
    return 0;
}

static int cmdEcho(int argc, char **argv) {
    bool nl = true;
    int i = 1;
    if (i < argc && strcmp(argv[i], "-n") == 0) { nl = false; i++; }
    for (; i < argc; ++i) {
        fputs(argv[i], stdout);
        if (i + 1 < argc) putchar(' ');
    }
    if (nl) putchar('\n');
    return 0;
}

extern char **environ;
static int cmdEnv(int argc, char **argv) {
    (void)argc; (void)argv;
    for (char **e = environ; e && *e; ++e) puts(*e);
    return 0;
}

static int cmdExport(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        char *eq = strchr(argv[i], '=');
        if (!eq || eq == argv[i]) continue;
        *eq = '\0';
        setenv(argv[i], eq + 1, 1);
        *eq = '=';
    }
    return 0;
}

static int cmdId(int argc, char **argv) {
    (void)argc; (void)argv;
    uid_t uid = getuid(), euid = geteuid();
    gid_t gid = getgid(), egid = getegid();
    struct passwd *pw = getpwuid(uid);
    struct group *gr = getgrgid(gid);
    printf("uid=%u(%s) gid=%u(%s) euid=%u egid=%u\n",
           uid, pw ? pw->pw_name : "?", gid, gr ? gr->gr_name : "?", euid, egid);
    return 0;
}

static int cmdUname(int argc, char **argv) {
    struct utsname u;
    if (uname(&u) != 0) return 1;
    if (argc >= 2 && strcmp(argv[1], "-a") == 0) {
        printf("%s %s %s %s %s\n", u.sysname, u.nodename, u.release, u.version, u.machine);
    } else if (argc >= 2 && strcmp(argv[1], "-r") == 0) {
        puts(u.release);
    } else if (argc >= 2 && strcmp(argv[1], "-m") == 0) {
        puts(u.machine);
    } else {
        puts(u.sysname);
    }
    return 0;
}

static int cmdUptime(int argc, char **argv) {
    (void)argc; (void)argv;
    struct timeval boottime;
    size_t sz = sizeof(boottime);
    if (sysctlbyname("kern.boottime", &boottime, &sz, NULL, 0) != 0) {
        fprintf(stderr, "uptime: kern.boottime failed: %s\n", strerror(errno));
        return 1;
    }
    time_t now = time(NULL);
    long up = (long)(now - boottime.tv_sec);
    if (up < 0) up = 0;
    printf("up %ldd %02ld:%02ld:%02ld\n", up / 86400, (up % 86400) / 3600, (up % 3600) / 60, up % 60);
    return 0;
}

static int cmdDf(int argc, char **argv) {
    printf("%-12s %-10s %10s %10s %10s %s\n", "FS", "TYPE", "SIZE_MB", "USED_MB", "AVAIL_MB", "MOUNT");
    if (argc >= 2) {
        for (int i = 1; i < argc; ++i) {
            struct statfs s;
            if (statfs(argv[i], &s) != 0) { fprintf(stderr, "df: %s: %s\n", argv[i], strerror(errno)); continue; }
            double bs = (double)s.f_bsize / (1024.0 * 1024.0);
            double tot = (double)s.f_blocks * bs;
            double avail = (double)s.f_bavail * bs;
            double used = tot - (double)s.f_bfree * bs;
            printf("%-12s %-10s %10.1f %10.1f %10.1f %s\n",
                   s.f_mntfromname, s.f_fstypename, tot, used, avail, s.f_mntonname);
        }
        return 0;
    }
    struct statfs *mnts = NULL;
    int n = getmntinfo(&mnts, MNT_NOWAIT);
    for (int i = 0; i < n; ++i) {
        double bs = (double)mnts[i].f_bsize / (1024.0 * 1024.0);
        double tot = (double)mnts[i].f_blocks * bs;
        double avail = (double)mnts[i].f_bavail * bs;
        double used = tot - (double)mnts[i].f_bfree * bs;
        printf("%-12s %-10s %10.1f %10.1f %10.1f %s\n",
               mnts[i].f_mntfromname, mnts[i].f_fstypename, tot, used, avail, mnts[i].f_mntonname);
    }
    return 0;
}

// The reset below does not unmount anything: an idle system can hold minutes of APFS changes in memory only, and all of them would
// be lost. F_FULLFSYNC on the data volume commits them and flushes the UFS write cache.
static int commitDataVolume(void) {
    const int fd = open("/private/var", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
#ifdef F_FULLFSYNC
    const int rc = fcntl(fd, F_FULLFSYNC);
#else
    const int rc = fsync(fd);
#endif
    const int saved = errno;
    close(fd);
    errno = saved;
    return rc;
}

static int cmdRebootFastboot(int argc, char **argv) {
    int32_t mode = 1;
    if (argc >= 2 && strcmp(argv[1], "--mark-only") == 0) mode = 2;
    if (mode == 1) {
        sync();
        if (commitDataVolume() != 0) fprintf(stderr, "reboot-fastboot: data volume not flushed: %s\n", strerror(errno));
    }
    printf("reboot-fastboot: hw.unixnu_reboot_bootloader=%d\n", mode);
    fflush(stdout);
    if (sysctlbyname("hw.unixnu_reboot_bootloader", NULL, NULL, &mode, sizeof(mode)) != 0) {
        fprintf(stderr, "reboot-fastboot: sysctl failed: %s\n", strerror(errno));
        return 1;
    }
    return 0;
}

static int cmdSleep(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: sleep <seconds>\n");
        return 1;
    }
    char *endp = NULL;
    double secs = strtod(argv[1], &endp);
    if (!endp || *endp != '\0' || secs < 0.0 || secs > 3600.0) {
        fprintf(stderr, "sleep: invalid duration '%s'\n", argv[1]);
        return 1;
    }
    struct timespec ts;
    ts.tv_sec = (time_t)secs;
    ts.tv_nsec = (long)((secs - (double)ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
    return 0;
}

static int cmdOpenApp(int argc, char **argv) {
    int argi = 1;
    bool unlock = true;
    if (argi < argc && strcmp(argv[argi], "--no-unlock") == 0) {
        unlock = false;
        argi++;
    }
    if (argi >= argc || !argv[argi][0]) {
        fprintf(stderr, "usage: openapp [--no-unlock] <bundleID>\n");
        return 1;
    }
    @autoreleasepool {
        const char *bidC = argv[argi];
        NSString *bundleID = [NSString stringWithUTF8String:bidC];
        if (!bundleID) return 1;

        // 1. Primary path: FrontBoardServices FBSOpenApplicationService (native iOS SpringBoard path).
        void *fbs = dlopen("/System/Library/PrivateFrameworks/FrontBoardServices.framework/FrontBoardServices", RTLD_LAZY);
        Class svcCls = fbs ? objc_getClass("FBSOpenApplicationService") : Nil;
        Class optCls = fbs ? objc_getClass("FBSOpenApplicationOptions") : Nil;
        if (svcCls && optCls) {
            SEL defSel = sel_registerName("serviceWithDefaultShellEndpoint");
            SEL optSel = sel_registerName("optionsWithDictionary:");
            SEL openSel = sel_registerName("openApplication:withOptions:completion:");
            if ([svcCls respondsToSelector:defSel] && [optCls respondsToSelector:optSel]) {
                id svc = ((id (*)(id, SEL))objc_msgSend)((id)svcCls, defSel);
                NSMutableDictionary *optDict = [NSMutableDictionary dictionary];
                if (unlock) {
                    NSString *unlockKey = @"__UnlockDevice";
                    void *sym = dlsym(fbs, "FBSOpenApplicationOptionKeyUnlockDevice");
                    if (sym) {
                        NSString * __unsafe_unretained *kp = (NSString * __unsafe_unretained *)sym;
                        if (*kp && [*kp isKindOfClass:[NSString class]]) unlockKey = *kp;
                    }
                    optDict[unlockKey] = @YES;
                }
                id opts = ((id (*)(id, SEL, id))objc_msgSend)((id)optCls, optSel, optDict);
                if (svc && [svc respondsToSelector:openSel]) {
                    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                    __block BOOL launched = NO;
                    __block NSString *errDesc = nil;
                    __block NSString *errDom = nil;
                    __block NSInteger errCode = 0;
                    void (^completion)(id, NSError *) = ^(id process, NSError *err) {
                        if (err) {
                            errDesc = [err localizedDescription];
                            errDom = [err domain];
                            errCode = [err code];
                        } else if (process) {
                            launched = YES;
                        } else {
                            launched = YES;
                        }
                        dispatch_semaphore_signal(sem);
                    };
                    ((void (*)(id, SEL, id, id, id))objc_msgSend)(svc, openSel, bundleID, opts, completion);
                    long waitRc = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC));
                    if (waitRc == 0 && launched) {
                        printf("openapp: launched %s (FBS%s)\n", bidC, unlock ? "+unlock" : "");
                        return 0;
                    }
                    fprintf(stderr, "openapp: FBS %s: %s (dom=%s code=%ld)\n", bidC,
                            waitRc != 0 ? "timeout" : (errDesc ? errDesc.UTF8String : "failed"),
                            errDom ? errDom.UTF8String : "-", (long)errCode);
                }
            }
        }

        // 2. Fallback: CoreServices/MobileCoreServices LSApplicationWorkspace.
        void *cs = dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LAZY);
        if (!cs) cs = dlopen("/System/Library/Frameworks/MobileCoreServices.framework/MobileCoreServices", RTLD_LAZY);
        (void)cs;
        Class wsCls = objc_getClass("LSApplicationWorkspace");
        if (wsCls) {
            SEL defSel = sel_registerName("defaultWorkspace");
            SEL openSel = sel_registerName("openApplicationWithBundleID:");
            if ([wsCls respondsToSelector:defSel]) {
                id ws = ((id (*)(id, SEL))objc_msgSend)((id)wsCls, defSel);
                if (ws && [ws respondsToSelector:openSel]) {
                    BOOL ok = ((BOOL (*)(id, SEL, id))objc_msgSend)(ws, openSel, bundleID);
                    if (ok) {
                        printf("openapp: launched %s (LS)\n", bidC);
                        return 0;
                    }
                    fprintf(stderr, "openapp: LS openApplicationWithBundleID(%s) returned NO\n", bidC);
                    return 1;
                }
            }
        }
        fprintf(stderr, "openapp: neither FBSOpenApplicationService nor LSApplicationWorkspace available\n");
        return 1;
    }
}

static void queryMainDisplaySize(int *outW, int *outH) {
    int width = 1080;
    int height = 2400;
    Class cadCls = objc_getClass("CADisplay");
    SEL mainSel = sel_registerName("mainDisplay");
    SEL modeSel = sel_registerName("currentMode");
    SEL wSel = sel_registerName("width");
    SEL hSel = sel_registerName("height");
    if (cadCls && [cadCls respondsToSelector:mainSel]) {
        id disp = ((id (*)(id, SEL))objc_msgSend)((id)cadCls, mainSel);
        if (disp && [disp respondsToSelector:modeSel]) {
            id mode = ((id (*)(id, SEL))objc_msgSend)(disp, modeSel);
            if (mode && [mode respondsToSelector:wSel] && [mode respondsToSelector:hSel]) {
                unsigned long mw = ((unsigned long (*)(id, SEL))objc_msgSend)(mode, wSel);
                unsigned long mh = ((unsigned long (*)(id, SEL))objc_msgSend)(mode, hSel);
                if (mw >= 64 && mw <= 8192 && mh >= 64 && mh <= 8192) {
                    width = (int)mw;
                    height = (int)mh;
                }
            }
        }
    }
    if (outW) *outW = width;
    if (outH) *outH = height;
}

typedef struct {
    CFTypeRef (*ClientCreate)(CFAllocatorRef);
    void (*ClientDispatch)(CFTypeRef, CFTypeRef);
    CFTypeRef (*CreateDigitizer)(CFAllocatorRef, uint64_t, uint32_t, uint32_t, uint32_t,
                                 uint32_t, uint32_t, double, double, double, double, double,
                                 bool, bool, uint32_t);
    CFTypeRef (*CreateFinger)(CFAllocatorRef, uint64_t, uint32_t, uint32_t, uint32_t,
                              double, double, double, double, double, bool, bool, uint32_t);
    void (*AppendEvent)(CFTypeRef, CFTypeRef, uint32_t);
    void (*SetIntVal)(CFTypeRef, uint32_t, CFIndex);
    void (*SetFloatVal)(CFTypeRef, uint32_t, double);
    void (*SetSenderID)(CFTypeRef, uint64_t);
} fx_hid_api;

static bool loadHidApi(fx_hid_api *api) {
    memset(api, 0, sizeof(*api));
    void *h = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = RTLD_DEFAULT;
    api->ClientCreate    = (CFTypeRef (*)(CFAllocatorRef))dlsym(h, "IOHIDEventSystemClientCreate");
    api->ClientDispatch  = (void (*)(CFTypeRef, CFTypeRef))dlsym(h, "IOHIDEventSystemClientDispatchEvent");
    api->CreateDigitizer = (CFTypeRef (*)(CFAllocatorRef, uint64_t, uint32_t, uint32_t, uint32_t,
                                          uint32_t, uint32_t, double, double, double, double, double,
                                          bool, bool, uint32_t))dlsym(h, "IOHIDEventCreateDigitizerEvent");
    api->CreateFinger    = (CFTypeRef (*)(CFAllocatorRef, uint64_t, uint32_t, uint32_t, uint32_t,
                                          double, double, double, double, double, bool, bool, uint32_t))
                               dlsym(h, "IOHIDEventCreateDigitizerFingerEvent");
    api->AppendEvent     = (void (*)(CFTypeRef, CFTypeRef, uint32_t))dlsym(h, "IOHIDEventAppendEvent");
    api->SetIntVal       = (void (*)(CFTypeRef, uint32_t, CFIndex))dlsym(h, "IOHIDEventSetIntegerValue");
    api->SetFloatVal     = (void (*)(CFTypeRef, uint32_t, double))dlsym(h, "IOHIDEventSetFloatValue");
    api->SetSenderID     = (void (*)(CFTypeRef, uint64_t))dlsym(h, "IOHIDEventSetSenderID");
    return api->ClientCreate && api->ClientDispatch && api->CreateDigitizer &&
           api->CreateFinger && api->AppendEvent && api->SetIntVal;
}

static void dispatchTouchEvent(const fx_hid_api *hid, CFTypeRef client,
                               double nx, double ny, uint32_t mask, bool touching) {
    if (nx < 0.0) nx = 0.0;
    if (nx > 1.0) nx = 1.0;
    if (ny < 0.0) ny = 0.0;
    if (ny > 1.0) ny = 1.0;
    uint64_t ts = mach_absolute_time();
    CFTypeRef hand = hid->CreateDigitizer(
        kCFAllocatorDefault, ts, 3u /* Hand */, 0u, 0u, mask, 0u,
        nx, ny, 0.0, touching ? 1.0 : 0.0, 0.0, touching, touching, 0u);
    if (!hand) return;
    CFTypeRef finger = hid->CreateFinger(
        kCFAllocatorDefault, ts, 1u, 2u, mask,
        nx, ny, 0.0, touching ? 1.0 : 0.0, 0.0, touching, touching, 0u);
    if (finger) {
        if (hid->SetFloatVal) {
            hid->SetFloatVal(finger, (11u << 16) | 20u /* MajorRadius */, 5.0);
            hid->SetFloatVal(finger, (11u << 16) | 21u /* MinorRadius */, 5.0);
        }
        hid->SetIntVal(finger, (11u << 16) | 25u /* IsDisplayIntegrated */, 1);
        hid->AppendEvent(hand, finger, 0u);
        CFRelease(finger);
    }
    hid->SetIntVal(hand, 4u /* kIOHIDEventFieldIsBuiltIn */, 1);
    hid->SetIntVal(hand, (11u << 16) | 25u /* IsDisplayIntegrated */, 1);
    if (hid->SetSenderID) {
        hid->SetSenderID(hand, 0x8000000817319372ULL);
    }
    hid->ClientDispatch(client, hand);
    CFRelease(hand);
}

static void sleepMs(int ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

static void normalizeTouchCoord(double x, double y, int w, int h, double *nx, double *ny) {
    if (x >= 0.0 && x <= 1.0 && y >= 0.0 && y <= 1.0) {
        *nx = x;
        *ny = y;
    } else {
        *nx = (w > 0) ? (x / (double)w) : 0.5;
        *ny = (h > 0) ? (y / (double)h) : 0.5;
    }
}

static int cmdTap(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: tap <x> <y> [hold_ms]\n");
        return 1;
    }
    char *ex = NULL, *ey = NULL;
    double x = strtod(argv[1], &ex);
    double y = strtod(argv[2], &ey);
    if (!ex || *ex != '\0' || !ey || *ey != '\0' || !isfinite(x) || !isfinite(y)) {
        fprintf(stderr, "tap: invalid coordinates '%s' '%s'\n", argv[1], argv[2]);
        return 1;
    }
    int holdMs = (argc >= 4) ? parseIntArg(argv[3], 50) : 50;
    if (holdMs < 10) holdMs = 10;
    if (holdMs > 5000) holdMs = 5000;

    @autoreleasepool {
        fx_hid_api hid;
        if (!loadHidApi(&hid)) {
            fprintf(stderr, "tap: IOHIDEvent digitizer symbols unavailable\n");
            return 1;
        }
        CFTypeRef client = hid.ClientCreate(kCFAllocatorDefault);
        if (!client) {
            fprintf(stderr, "tap: IOHIDEventSystemClientCreate failed\n");
            return 1;
        }
        int w = 1080, h = 2400;
        queryMainDisplaySize(&w, &h);
        double nx = 0.5, ny = 0.5;
        normalizeTouchCoord(x, y, w, h, &nx, &ny);

        dispatchTouchEvent(&hid, client, nx, ny, 0x07u /* Range|Touch|Position */, true);
        sleepMs(holdMs);
        dispatchTouchEvent(&hid, client, nx, ny, 0x03u /* Range|Touch */, false);
        CFRelease(client);
        printf("tap: (%.1f, %.1f) -> norm(%.4f, %.4f) on %dx%d hold=%dms\n", x, y, nx, ny, w, h, holdMs);
        return 0;
    }
}

static int cmdDisplay(int argc, char **argv) {
    (void)argc; (void)argv;
    @autoreleasepool {
        dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore", RTLD_LAZY | RTLD_GLOBAL);
        Class cadCls = objc_getClass("CADisplay");
        id disp = nil;
        if (cadCls) {
            SEL mainSel = sel_registerName("mainDisplay");
            if ([cadCls respondsToSelector:mainSel])
                disp = ((id (*)(id, SEL))objc_msgSend)((id)cadCls, mainSel);
        }
        printf("display: CADisplay=%p main=%p\n", cadCls, disp);
        if (!disp) return 1;
        static const char *const keys[] = {
            "name", "deviceName", "maximumFramesPerSecond", "refreshRate",
            "bounds", "nativeBounds", "currentMode", "availableModes"
        };
        for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
            NSString *key = [NSString stringWithUTF8String:keys[i]];
            SEL sel = NSSelectorFromString(key);
            if (![disp respondsToSelector:sel]) {
                printf("display: %s = (unsupported)\n", keys[i]);
                continue;
            }
            @try {
                id val = [disp valueForKey:key];
                printf("display: %s = %s\n", keys[i], val ? [[val description] UTF8String] : "(nil)");
            } @catch (NSException *ex) {
                printf("display: %s = (exception %s)\n", keys[i], ex.reason ? ex.reason.UTF8String : "?");
            }
        }
        SEL curSel = sel_registerName("currentMode");
        if ([disp respondsToSelector:curSel]) {
            id mode = ((id (*)(id, SEL))objc_msgSend)(disp, curSel);
            if (mode) {
                static const char *const mkeys[] = {"width", "height", "pixelSize", "refreshRate"};
                for (unsigned i = 0; i < sizeof(mkeys) / sizeof(mkeys[0]); ++i) {
                    NSString *mk = [NSString stringWithUTF8String:mkeys[i]];
                    SEL s = NSSelectorFromString(mk);
                    if (![mode respondsToSelector:s]) {
                        printf("display: mode.%s = (unsupported)\n", mkeys[i]);
                        continue;
                    }
                    @try {
                        id v = [mode valueForKey:mk];
                        printf("display: mode.%s = %s\n", mkeys[i], v ? [[v description] UTF8String] : "(nil)");
                    } @catch (NSException *ex) {
                        printf("display: mode.%s = (exception %s)\n", mkeys[i], ex.reason ? ex.reason.UTF8String : "?");
                    }
                }
            }
        }
    }
    return 0;
}

static int cmdSwipe(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: swipe <x1> <y1> <x2> <y2> [duration_ms] [step_ms]\n");
        return 1;
    }
    char *e1 = NULL, *e2 = NULL, *e3 = NULL, *e4 = NULL;
    double x1 = strtod(argv[1], &e1);
    double y1 = strtod(argv[2], &e2);
    double x2 = strtod(argv[3], &e3);
    double y2 = strtod(argv[4], &e4);
    if (!e1 || *e1 || !e2 || *e2 || !e3 || *e3 || !e4 || *e4 ||
        !isfinite(x1) || !isfinite(y1) || !isfinite(x2) || !isfinite(y2)) {
        fprintf(stderr, "swipe: invalid coordinates\n");
        return 1;
    }
    int durMs = (argc >= 6) ? parseIntArg(argv[5], 300) : 300;
    if (durMs < 20) durMs = 20;
    if (durMs > 5000) durMs = 5000;
    int stepMsArg = (argc >= 7) ? parseIntArg(argv[6], 0) : 0;

    @autoreleasepool {
        fx_hid_api hid;
        if (!loadHidApi(&hid)) {
            fprintf(stderr, "swipe: IOHIDEvent digitizer symbols unavailable\n");
            return 1;
        }
        CFTypeRef client = hid.ClientCreate(kCFAllocatorDefault);
        if (!client) {
            fprintf(stderr, "swipe: IOHIDEventSystemClientCreate failed\n");
            return 1;
        }
        int w = 1080, h = 2400;
        queryMainDisplaySize(&w, &h);
        double nx1 = 0.5, ny1 = 0.5, nx2 = 0.5, ny2 = 0.5;
        normalizeTouchCoord(x1, y1, w, h, &nx1, &ny1);
        normalizeTouchCoord(x2, y2, w, h, &nx2, &ny2);

        int steps = 0;
        int stepMs = 0;
        if (stepMsArg >= 1) {
            stepMs = stepMsArg > 250 ? 250 : stepMsArg;
            steps = durMs / stepMs;
            if (steps < 2) {
                steps = 2;
                stepMs = durMs / 2;
                if (stepMs < 1) stepMs = 1;
            }
            if (steps > 600) steps = 600;
        } else {
            steps = durMs / 16;
            if (steps < 2) steps = 2;
            if (steps > 120) steps = 120;
            stepMs = durMs / steps;
            if (stepMs < 5) stepMs = 5;
        }

        dispatchTouchEvent(&hid, client, nx1, ny1, 0x07u /* Range|Touch|Position */, true);
        for (int i = 1; i <= steps; ++i) {
            sleepMs(stepMs);
            double t = (double)i / (double)steps;
            dispatchTouchEvent(&hid, client, nx1 + (nx2 - nx1) * t, ny1 + (ny2 - ny1) * t,
                               0x04u /* Position */, true);
        }
        sleepMs(16);
        dispatchTouchEvent(&hid, client, nx2, ny2, 0x03u /* Range|Touch */, false);
        CFRelease(client);
        printf("swipe: (%.1f,%.1f)->(%.1f,%.1f) steps=%d step=%dms dur=%dms\n", x1, y1, x2, y2, steps, stepMs, durMs);
        return 0;
    }
}

static NSString *resolveIOSurfKey(void *iosLib, const char *symName, NSString *fallback) {
    CFStringRef *p = (CFStringRef *)dlsym(iosLib, symName);
    return (p && *p) ? (__bridge NSString *)(*p) : fallback;
}

static int cmdScreenshot(int argc, char **argv) {
    const char *outPath = (argc >= 2 && argv[1][0]) ? argv[1] : "/tmp/screen.ppm";
    bool toStdout = (strcmp(outPath, "-") == 0);
    @autoreleasepool {
        void *iosLib = dlopen("/System/Library/Frameworks/IOSurface.framework/IOSurface", RTLD_LAZY);
        void *qcLib = dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore", RTLD_LAZY);
        if (!iosLib || !qcLib) {
            fprintf(stderr, "screenshot: dlopen failed (ios=%p qc=%p)\n", iosLib, qcLib);
            return 1;
        }
        typedef CFTypeRef (*IOSurfCreateFn)(CFDictionaryRef);
        typedef kern_return_t (*IOSurfLockFn)(CFTypeRef, uint32_t, uint32_t *);
        typedef kern_return_t (*IOSurfUnlockFn)(CFTypeRef, uint32_t, uint32_t *);
        typedef void *(*IOSurfGetBaseFn)(CFTypeRef);
        typedef size_t (*IOSurfGetBprFn)(CFTypeRef);
        typedef void (*CARenderDispFn)(kern_return_t, CFStringRef, CFTypeRef, int, int);

        IOSurfCreateFn surfCreate = (IOSurfCreateFn)dlsym(iosLib, "IOSurfaceCreate");
        IOSurfLockFn surfLock = (IOSurfLockFn)dlsym(iosLib, "IOSurfaceLock");
        IOSurfUnlockFn surfUnlock = (IOSurfUnlockFn)dlsym(iosLib, "IOSurfaceUnlock");
        IOSurfGetBaseFn surfBase = (IOSurfGetBaseFn)dlsym(iosLib, "IOSurfaceGetBaseAddress");
        IOSurfGetBprFn surfBpr = (IOSurfGetBprFn)dlsym(iosLib, "IOSurfaceGetBytesPerRow");
        CARenderDispFn renderDisp = (CARenderDispFn)dlsym(qcLib, "CARenderServerRenderDisplay");

        if (!surfCreate || !surfLock || !surfUnlock || !surfBase || !surfBpr || !renderDisp) {
            fprintf(stderr, "screenshot: missing symbols (create=%p render=%p)\n", surfCreate, renderDisp);
            return 1;
        }

        // Default to Xiaomi 13 (fuxi) native LCD resolution; override from CADisplay if available.
        int width = 1080;
        int height = 2400;
        Class cadCls = objc_getClass("CADisplay");
        SEL mainSel = sel_registerName("mainDisplay");
        SEL modeSel = sel_registerName("currentMode");
        SEL wSel = sel_registerName("width");
        SEL hSel = sel_registerName("height");
        if (cadCls && [cadCls respondsToSelector:mainSel]) {
            id disp = ((id (*)(id, SEL))objc_msgSend)((id)cadCls, mainSel);
            if (disp && [disp respondsToSelector:modeSel]) {
                id mode = ((id (*)(id, SEL))objc_msgSend)(disp, modeSel);
                if (mode && [mode respondsToSelector:wSel] && [mode respondsToSelector:hSel]) {
                    unsigned long mw = ((unsigned long (*)(id, SEL))objc_msgSend)(mode, wSel);
                    unsigned long mh = ((unsigned long (*)(id, SEL))objc_msgSend)(mode, hSel);
                    if (mw >= 64 && mw <= 8192 && mh >= 64 && mh <= 8192) {
                        width = (int)mw;
                        height = (int)mh;
                    }
                }
            }
        }

        NSString *kW   = resolveIOSurfKey(iosLib, "kIOSurfaceWidth", @"IOSurfaceWidth");
        NSString *kH   = resolveIOSurfKey(iosLib, "kIOSurfaceHeight", @"IOSurfaceHeight");
        NSString *kBPE = resolveIOSurfKey(iosLib, "kIOSurfaceBytesPerElement", @"IOSurfaceBytesPerElement");
        NSString *kBPR = resolveIOSurfKey(iosLib, "kIOSurfaceBytesPerRow", @"IOSurfaceBytesPerRow");
        NSString *kAS  = resolveIOSurfKey(iosLib, "kIOSurfaceAllocSize", @"IOSurfaceAllocSize");
        NSString *kPF  = resolveIOSurfKey(iosLib, "kIOSurfacePixelFormat", @"IOSurfacePixelFormat");
        NSString *kG   = resolveIOSurfKey(iosLib, "kIOSurfaceIsGlobal", @"IOSurfaceIsGlobal");

        size_t bpr = (((size_t)width * 4u) + 63u) & ~63u;
        size_t allocSz = bpr * (size_t)height;
        NSArray<NSDictionary *> *attempts = @[
            @{ kW: @(width), kH: @(height), kBPE: @4, kBPR: @(bpr), kAS: @(allocSz), kPF: @((uint32_t)'BGRA'), kG: @YES },
            @{ kW: @(width), kH: @(height), kBPE: @4, kBPR: @(bpr), kPF: @((uint32_t)'BGRA'), kG: @YES },
            @{ kW: @(width), kH: @(height), kBPE: @4, kBPR: @(bpr), kAS: @(allocSz), kPF: @((uint32_t)'BGRA') },
            @{ kW: @(width), kH: @(height), kBPE: @4, kPF: @((uint32_t)'BGRA') },
            @{ kW: @(width), kH: @(height), kBPE: @4, kBPR: @(bpr), kPF: @((uint32_t)0) },
        ];
        CFTypeRef surf = NULL;
        size_t attemptIdx = 0;
        for (size_t i = 0; i < attempts.count; ++i) {
            surf = surfCreate((__bridge CFDictionaryRef)attempts[i]);
            if (surf) {
                attemptIdx = i;
                break;
            }
        }
        if (!surf) {
            fprintf(stderr, "screenshot: IOSurfaceCreate(%dx%d bpr=%zu alloc=%zu) failed (sym kW=%d kG=%d)\n",
                    width, height, bpr, allocSz,
                    dlsym(iosLib, "kIOSurfaceWidth") != NULL,
                    dlsym(iosLib, "kIOSurfaceIsGlobal") != NULL);
            return 1;
        }
        (void)attemptIdx;

        renderDisp(0, CFSTR("LCD"), surf, 0, 0);
        // The call returns before the GPU is done and the lock does not wait for it: without this the top rows miss layers.
        usleep(50000);

        uint32_t seed = 0;
        if (surfLock(surf, 1 /* kIOSurfaceLockReadOnly */, &seed) != 0) {
            CFRelease(surf);
            fprintf(stderr, "screenshot: IOSurfaceLock failed\n");
            return 1;
        }
        const uint8_t *base = (const uint8_t *)surfBase(surf);
        size_t actualBpr = surfBpr(surf);
        if (!base || actualBpr < (size_t)width * 4u) {
            surfUnlock(surf, 1, &seed);
            CFRelease(surf);
            fprintf(stderr, "screenshot: invalid surface base=%p bpr=%zu\n", base, actualBpr);
            return 1;
        }

        FILE *fp = toStdout ? stdout : fopen(outPath, "wb");
        if (!fp) {
            int err = errno;
            surfUnlock(surf, 1, &seed);
            CFRelease(surf);
            fprintf(stderr, "screenshot: fopen(%s): %s\n", outPath, strerror(err));
            return 1;
        }

        fprintf(fp, "P6\n%d %d\n255\n", width, height);
        size_t rowBytes = (size_t)width * 3u;
        uint8_t *row = (uint8_t *)malloc(rowBytes);
        int rc = 0;
        if (!row) {
            rc = 1;
        } else {
            for (int y = 0; y < height; y++) {
                const uint8_t *src = base + (size_t)y * actualBpr;
                for (int x = 0; x < width; x++) {
                    row[x * 3 + 0] = src[x * 4 + 2]; // R
                    row[x * 3 + 1] = src[x * 4 + 1]; // G
                    row[x * 3 + 2] = src[x * 4 + 0]; // B
                }
                if (fwrite(row, 1, rowBytes, fp) != rowBytes) {
                    rc = 1;
                    break;
                }
            }
            free(row);
        }
        if (fflush(fp) != 0) rc = 1;
        if (!toStdout) fclose(fp);
        surfUnlock(surf, 1, &seed);
        CFRelease(surf);
        if (rc != 0) {
            fprintf(stderr, "screenshot: write failed\n");
            return 1;
        }
        if (!toStdout) {
            printf("screenshot: saved %dx%d PPM to %s\n", width, height, outPath);
        }
        return 0;
    }
}

static int cmdExit(int argc, char **argv) {
    gShouldExit = 1;
    gExitCode = (argc >= 2) ? parseIntArg(argv[1], gLastStatus) : gLastStatus;
    return gExitCode;
}

/* TMP_CAMDBG: temporary live camera debug builtin (removed after bring-up) */
static int cmdCamdbg(int argc, char **argv) {
    char in[512];
    size_t pos = 0;
    in[0] = '\0';
    for (int i = 1; i < argc; ++i) {
        size_t l = strlen(argv[i]);
        if (pos + l + 2 >= sizeof(in)) break;
        if (pos > 0) in[pos++] = ' ';
        memcpy(in + pos, argv[i], l);
        pos += l;
        in[pos] = '\0';
    }
    char out[2048];
    memset(out, 0, sizeof(out));
    size_t outLen = sizeof(out) - 1;
    if (sysctlbyname("hw.fuxi_cam_dbg", out, &outLen, pos ? in : NULL, pos ? (pos + 1) : 0) != 0) {
        fprintf(stderr, "camdbg: sysctl hw.fuxi_cam_dbg failed: %s\n", strerror(errno));
        return 1;
    }
    fputs(out, stdout);
    return 0;
}

// ---------------------------------------------------------------------------
// Command dispatch, tokenizer, redirection, pipes, and chaining
// ---------------------------------------------------------------------------
typedef int (*builtin_fn)(int argc, char **argv);
typedef struct { const char *name; builtin_fn fn; } builtin_entry;

static const builtin_entry kBuiltins[] = {
    {"help",      cmdHelp},
    {"dmesg",     cmdDmesg},
    {"logstream", cmdLogstream},
    {"ps",        cmdPs},
    {"sysctl",    cmdSysctl},
    {"openapp",   cmdOpenApp},
    {"tap",       cmdTap},
    {"swipe",     cmdSwipe},
    {"display",   cmdDisplay},
    {"screenshot", cmdScreenshot},
    {"reboot-fastboot", cmdRebootFastboot},
    {"camdbg",    cmdCamdbg},
    {"sleep",     cmdSleep},
    {"bootlog",   cmdBootlog},
#if __APPLE__
    {"shadercache", cmdShadercache},
#endif
    {"ioreg",     cmdIoreg},
    {"kill",      cmdKill},
    {"killall",   cmdKillall},
    {"ls",        cmdLs},
    {"cat",       cmdCat},
    {"head",      cmdHead},
    {"tail",      cmdTail},
    {"grep",      cmdGrep},
    {"find",      cmdFind},
    {"stat",      cmdStat},
    {"rm",        cmdRm},
    {"mkdir",     cmdMkdir},
    {"cp",        cmdCp},
    {"mv",        cmdMv},
    {"chmod",     cmdChmod},
    {"hexdump",   cmdHexdump},
    {"pwd",       cmdPwd},
    {"cd",        cmdCd},
    {"echo",      cmdEcho},
    {"env",       cmdEnv},
    {"export",    cmdExport},
    {"id",        cmdId},
    {"uname",     cmdUname},
    {"uptime",    cmdUptime},
    {"df",        cmdDf},
    {"exit",      cmdExit},
    {NULL,        NULL},
};

static builtin_fn findBuiltin(const char *name) {
    for (int i = 0; kBuiltins[i].name; ++i) {
        if (strcmp(name, kBuiltins[i].name) == 0) return kBuiltins[i].fn;
    }
    return NULL;
}

enum TokKind { TOK_WORD, TOK_SEMI, TOK_AND, TOK_OR, TOK_PIPE, TOK_REDIR_OUT, TOK_REDIR_APP, TOK_REDIR_IN, TOK_END };
typedef struct { enum TokKind kind; char *text; } Token;

static Token *tokenize(const char *src, size_t *outCount) {
    size_t cap = 32, count = 0;
    Token *toks = (Token *)malloc(cap * sizeof(Token));
    const char *p = src;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p || *p == '#') break;
        if (count + 2 >= cap) {
            cap *= 2;
            toks = (Token *)realloc(toks, cap * sizeof(Token));
        }
        if (p[0] == '&' && p[1] == '&') { toks[count++] = (Token){TOK_AND, NULL}; p += 2; continue; }
        if (p[0] == '|' && p[1] == '|') { toks[count++] = (Token){TOK_OR, NULL}; p += 2; continue; }
        if (p[0] == '>' && p[1] == '>') { toks[count++] = (Token){TOK_REDIR_APP, NULL}; p += 2; continue; }
        if (*p == ';') { toks[count++] = (Token){TOK_SEMI, NULL}; p++; continue; }
        if (*p == '|') { toks[count++] = (Token){TOK_PIPE, NULL}; p++; continue; }
        if (*p == '>') { toks[count++] = (Token){TOK_REDIR_OUT, NULL}; p++; continue; }
        if (*p == '<') { toks[count++] = (Token){TOK_REDIR_IN, NULL}; p++; continue; }

        size_t wcap = 64, wlen = 0;
        char *w = (char *)malloc(wcap);
        while (*p && !isspace((unsigned char)*p) &&
               *p != ';' && *p != '|' && *p != '>' && *p != '<' &&
               !(p[0] == '&' && p[1] == '&')) {
            if (*p == '\'' || *p == '"') {
                char q = *p++;
                while (*p && *p != q) {
                    if (q == '"' && *p == '\\' && p[1]) p++;
                    if (wlen + 2 >= wcap) { wcap *= 2; w = (char *)realloc(w, wcap); }
                    w[wlen++] = *p++;
                }
                if (*p == q) p++;
            } else if (*p == '\\' && p[1]) {
                p++;
                if (wlen + 2 >= wcap) { wcap *= 2; w = (char *)realloc(w, wcap); }
                w[wlen++] = *p++;
            } else {
                if (wlen + 2 >= wcap) { wcap *= 2; w = (char *)realloc(w, wcap); }
                w[wlen++] = *p++;
            }
        }
        w[wlen] = '\0';
        toks[count++] = (Token){TOK_WORD, w};
    }
    toks[count++] = (Token){TOK_END, NULL};
    *outCount = count;
    return toks;
}

static void freeTokens(Token *toks, size_t count) {
    for (size_t i = 0; i < count; ++i) free(toks[i].text);
    free(toks);
}

static int runSimple(Token *toks, size_t start, size_t end, bool inSubprocess) {
    char *argv[256];
    int argc = 0;
    const char *redirOut = NULL, *redirIn = NULL;
    bool append = false;
    for (size_t i = start; i < end; ++i) {
        if ((toks[i].kind == TOK_REDIR_OUT || toks[i].kind == TOK_REDIR_APP) && i + 1 < end && toks[i + 1].kind == TOK_WORD) {
            redirOut = toks[i + 1].text;
            append = (toks[i].kind == TOK_REDIR_APP);
            i++;
        } else if (toks[i].kind == TOK_REDIR_IN && i + 1 < end && toks[i + 1].kind == TOK_WORD) {
            redirIn = toks[i + 1].text;
            i++;
        } else if (toks[i].kind == TOK_WORD && argc < 255) {
            argv[argc++] = toks[i].text;
        }
    }
    argv[argc] = NULL;
    if (argc == 0) return 0;

    int savedIn = -1, savedOut = -1;
    if (redirIn) {
        int fd = open(redirIn, O_RDONLY);
        if (fd < 0) { fprintf(stderr, "fuxi-sh: %s: %s\n", redirIn, strerror(errno)); return 1; }
        if (!inSubprocess) savedIn = dup(STDIN_FILENO);
        dup2(fd, STDIN_FILENO);
        close(fd);
    }
    if (redirOut) {
        int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
        int fd = open(redirOut, flags, 0644);
        if (fd < 0) {
            fprintf(stderr, "fuxi-sh: %s: %s\n", redirOut, strerror(errno));
            if (savedIn >= 0) { dup2(savedIn, STDIN_FILENO); close(savedIn); }
            return 1;
        }
        if (!inSubprocess) savedOut = dup(STDOUT_FILENO);
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }

    int rc = 0;
    builtin_fn fn = findBuiltin(argv[0]);
    if (fn) {
        rc = fn(argc, argv);
        fflush(stdout);
        fflush(stderr);
    } else {
        if (inSubprocess) {
            execvp(argv[0], argv);
            fprintf(stderr, "fuxi-sh: %s: %s\n", argv[0], strerror(errno));
            _exit(127);
        }
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "fuxi-sh: fork failed: %s\n", strerror(errno));
            rc = 1;
        } else if (pid == 0) {
            execvp(argv[0], argv);
            fprintf(stderr, "fuxi-sh: %s: %s\n", argv[0], strerror(errno));
            _exit(127);
        } else {
            int status = 0;
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            rc = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        }
    }

    if (savedOut >= 0) { dup2(savedOut, STDOUT_FILENO); close(savedOut); }
    if (savedIn >= 0) { dup2(savedIn, STDIN_FILENO); close(savedIn); }
    return rc;
}

static int runPipeline(Token *toks, size_t start, size_t end) {
    size_t segStarts[32], segEnds[32];
    int nsegs = 0;
    size_t s = start;
    for (size_t i = start; i <= end; ++i) {
        if (i == end || toks[i].kind == TOK_PIPE) {
            if (nsegs < 32) {
                segStarts[nsegs] = s;
                segEnds[nsegs] = i;
                nsegs++;
            }
            s = i + 1;
        }
    }
    if (nsegs == 1) return runSimple(toks, segStarts[0], segEnds[0], false);

    int prevRead = -1;
    pid_t pids[32];
    for (int k = 0; k < nsegs; ++k) {
        int pfd[2] = {-1, -1};
        if (k + 1 < nsegs && pipe(pfd) != 0) {
            if (prevRead >= 0) close(prevRead);
            return 1;
        }
        pid_t pid = fork();
        if (pid < 0) {
            if (prevRead >= 0) close(prevRead);
            if (pfd[0] >= 0) { close(pfd[0]); close(pfd[1]); }
            return 1;
        }
        if (pid == 0) {
            if (prevRead >= 0) { dup2(prevRead, STDIN_FILENO); close(prevRead); }
            if (pfd[1] >= 0) { dup2(pfd[1], STDOUT_FILENO); close(pfd[0]); close(pfd[1]); }
            int rc = runSimple(toks, segStarts[k], segEnds[k], true);
            fflush(stdout);
            fflush(stderr);
            _exit(rc);
        }
        pids[k] = pid;
        if (prevRead >= 0) close(prevRead);
        if (pfd[1] >= 0) close(pfd[1]);
        prevRead = pfd[0];
    }
    int lastRc = 0;
    for (int k = 0; k < nsegs; ++k) {
        int status = 0;
        while (waitpid(pids[k], &status, 0) < 0 && errno == EINTR) {}
        if (k + 1 == nsegs) {
            lastRc = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        }
    }
    return lastRc;
}

static int evalLine(const char *line) {
    size_t count = 0;
    Token *toks = tokenize(line, &count);
    size_t pos = 0;
    int status = 0;
    bool skipNext = false;
    while (pos < count && toks[pos].kind != TOK_END && !gShouldExit) {
        size_t end = pos;
        while (end < count && toks[end].kind != TOK_END &&
               toks[end].kind != TOK_SEMI &&
               toks[end].kind != TOK_AND &&
               toks[end].kind != TOK_OR) {
            end++;
        }
        enum TokKind op = (end < count) ? toks[end].kind : TOK_END;
        if (!skipNext && end > pos) {
            status = runPipeline(toks, pos, end);
            gLastStatus = status;
        }
        if (op == TOK_AND) skipNext = (status != 0);
        else if (op == TOK_OR) skipNext = (status == 0);
        else skipNext = false;
        pos = (end < count) ? end + 1 : count;
    }
    freeTokens(toks, count);
    return gLastStatus;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (!getenv("PATH")) {
            setenv("PATH", "/usr/libexec:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        }
        if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
            return evalLine(argv[2]);
        }
        if (argc >= 2 && strcmp(argv[1], "-c") != 0 && argv[1][0] != '-') {
            FILE *f = fopen(argv[1], "r");
            if (!f) {
                fprintf(stderr, "fuxi-sh: %s: %s\n", argv[1], strerror(errno));
                return 1;
            }
            char *line = NULL;
            size_t cap = 0;
            while (!gShouldExit && getline(&line, &cap, f) > 0) {
                evalLine(line);
            }
            free(line);
            fclose(f);
            return gShouldExit ? gExitCode : gLastStatus;
        }
        bool interactive = isatty(STDIN_FILENO);
        char *line = NULL;
        size_t cap = 0;
        while (!gShouldExit) {
            if (interactive) {
                fputs("fuxi# ", stdout);
                fflush(stdout);
            }
            if (getline(&line, &cap, stdin) < 0) {
                if (interactive) putchar('\n');
                break;
            }
            evalLine(line);
        }
        free(line);
        return gShouldExit ? gExitCode : gLastStatus;
    }
}
