// SPDX-License-Identifier: MIT
// Board boot policy and built-in boot-args for Xiaomi 13 (fuxi, SM8550).
// Runs after writable persistent Data mounts, before the unchanged launchd exec.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/sysproto.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <pexpert/pexpert.h>

extern void boot_log_startup_result(const char *, int) __attribute__((weak_import));
extern uint32_t vm_compressor_mode __attribute__((weak_import));
extern int memorystatus_freeze_enabled __attribute__((weak_import));
static int policy_step(const char *stage, int result) {
    if (&boot_log_startup_result) boot_log_startup_result(stage, result);
    return result;
}
#define POLICY_CALL(stage, expression) (policy_step(stage " enter", 0), policy_step(stage " returned", (expression)))

static const char policy_head[] __attribute__((section("__DATA_CONST,__const"))) =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\"><dict>";
static const char policy_watchdogd[] __attribute__((section("__DATA_CONST,__const"))) =
    "<key>com.apple.watchdogd</key><true/>";
static const char policy_tail[] __attribute__((section("__DATA_CONST,__const"))) = "</dict></plist>\n";

// lite=1: background indexing / analytics / crash-loop daemons disabled on bring-up.
// CRITICAL: Never disable com.apple.CommCenter, com.apple.identityservicesd, com.apple.locationd,
// com.apple.passd, com.apple.apsd, com.apple.cameracaptured, com.apple.PerfPowerServices,
// com.apple.cloudd, com.apple.cloudphotod, com.apple.bird, com.apple.cdpd, com.apple.akd,
// com.apple.accountsd, com.apple.appleaccountd, com.apple.SecureBackupDaemon, or
// com.apple.ProtectedCloudKeySyncing — fuxi has active pure-kernel camera, SDX70 CommCenter,
// GNSS locationd, AppleAuthStore auth/iCloud/APNS, and native battery/thermal reporting.
// Always-disabled daemons whose Apple hardware (SEP FairPlay / GF2, U2/Rose UWB, macOS FSKit,
// Apple Always-On Sensor, MagSafe/Centauri NFC) does not exist on SM8550 Xiaomi 13. Kept separate
// from lite_jobs[] so disabling lite=0 does not re-enable crash-looping hardware-absent daemons
// (notably lskdd, whose launchd throttling deadlocks mediaplaybackd PKDGetSystemCPC sync XPC,
// and centaurid, which loops every 10 s after Chip::hasHardware: no, builtIn: no); individual
// labels remain overridable via enable-jobs=.
static const char always_disabled_jobs[] __attribute__((section("__DATA_CONST,__const"))) =
    "com.apple.fairplayd.H2,com.apple.fairplayd.A2,com.apple.lskdd,com.apple.nearbyd,"
    "com.apple.filesystems.fskitd,com.apple.aonsensed,com.apple.centaurid,"
    // Temporary performance/reset workarounds (P-010..P-012), overridable via enable-jobs=:
    // cameracaptured & PosterBoard (poster extension CAMetalLayerInvalid crash loop / reset),
    // and background analysis/indexing daemons that burn CPU+heat on every boot.
    "com.apple.cameracaptured,com.apple.PosterBoard,com.apple.mediaanalysisd,"
    "com.apple.photoanalysisd,com.apple.momentsd,com.apple.duetexpertd,com.apple.coreduetd,"
    "com.apple.siriinferenced,com.apple.siriknowledged,com.apple.siriactionsd,com.apple.modelcatalogd,"
    "com.apple.biomesyncd,com.apple.coresymbolicationd,com.apple.callintelligenced";

static const char lite_jobs[] __attribute__((section("__DATA_CONST,__const"))) =
    "com.apple.photoanalysisd,com.apple.mediaanalysisd,com.apple.mediastream.mstreamd,"
    "com.apple.findmy.findmybeaconingd,"
    "com.apple.softwareupdateservicesd,com.apple.ndoagent,com.apple.biomesyncd,"
    "com.apple.eyereliefd,"
    "com.apple.mobile.obliteration,com.apple.coreduetd,com.apple.perfpowermetricd,"
    "com.apple.siriinferenced,com.apple.siriknowledged,com.apple.siriactionsd,"
    "com.apple.duetexpertd,com.apple.modelcatalogd,com.apple.coresymbolicationd,"
    "com.apple.pfd";

// Always-on board switches (pexpert/gen/bootargs.c reads these after the bootloader command line,
// which always wins so any switch can be overridden at boot). Keeps board.toml kernel_args well
// below the 1000-byte bootloader limit while matching full SM8550/sheng performance & reliability.
// Switches that UniXNU-sheng enables only on macOS (platform-sleep, thermal-level, board-clock)
// stay gated to XNU_TARGET_OS_OSX; armcpu-edge=1 and armcpu-psci-idle=2 are enabled on iOS 27
// independently of platform-sleep to restore E/P cluster scheduling, goldShed, and core power-down.
// NOTE: vmm-hide is intentionally NOT set here because fuxi-vmm-present-proc-filter.patch defines
// the complete 47-process iOS 27 native_vmm_hide_default[] (including Weather/WeatherWidget,
// corebrightnessd, ControlCenter, wifip2pd, sharingd, rapportd, backboardd, CommCenter*, AppStore,
// Music, jetpackassetd, audiomxd, cameracaptured); setting vmm-hide= here would override that list.
char PE_builtin_boot_args[] =
    // The system apps are installed in Data (SystemAppMigrator, once), so no union over /Applications and the LaunchServices
    // store stays. ls-keep=0 rebuilds the store for one boot; staged-apps=1 copies the apps when Data has no copy yet.
    "staged-apps=1 owner-staged-apps=0 ls-keep=1 "
    "owner-dataprotect=1 uefi-watchdog=0 log=1 "
    "sched_preemption_disable_debug_mode=0 interrupt-masked-debug-mode=0 validation_disables=0x11040 "
    "timebase-user=1 cs-lazy=1 boot-payload-release=1 "
    "thermal=1 thermal-ms=100 cpufreq-boost=1 gpu-pool=0 "
    "gpu-dcvs-boost-ms=1000 gpu-dcvs-hid-boost=1 "
    "vsync-fixed=0 kernel_stack_pages=2 acm_fastsim=1 "
    "wifi-aspm=1 native-ufs-ah8=15 armcpu-psci-idle=2 armcpu-edge=1 armcpu-spi-mask=7 edge-pe-spill=1 "
    "edge-gpu-render-boost=2 " // prime core by demand and frame deadlines (kern.fuxi_prime_rule): 102 frames/s against 61 in use
    "phase1-obs=1 gpu-timeline=1 stall-diag=10 "
    "exec-env=iconservicesagent:CI_ENABLE_MPS=0 ci-mps=0 "
    "gpu-owned-coherent=1 disable-watchdogd=1 offline-legacy-cpu-present=1 sheng-video=1 "
    "lite=0 no-lc=1 jetsam-min-mb=256 "
    "ios-auth-compat=1 ios-store-compat=1 unixnu-fp-pager=1 thid_should_crash=0 "
    "m2m=1 m2m-vt=1 "
    "disable-jobs=com.apple.ReportMemoryException,com.apple.modelcatalogd" // modelcatalogd: Apple Intelligence models, 8 s of CPU after a start
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    " gop-timed-present=1 platform-sleep=1 thermal-level=1 board-clock=7"
#else
    " gop-timed-present=2" // kern.fuxi_timed_present: each frame at the refresh CoreAnimation asked for
#endif
    ;

static char policy[6144], jobs[256], enable_jobs[256];
volatile int sheng_watchdog_policy_status = -1;

// setup=1 or data-reset=2: remove Setup's completion flags once so this boot shows the Hello page.
static int sheng_boot_setup_reset(proc_t p, uint64_t scratch) {
    static const char *const files[] = {
        "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist",
        "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.notbackedup.plist"
    };
    for (unsigned i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        int32_t result = 0;
        int error = copyout(files[i], scratch, strlen(files[i]) + 1);
        if (error) return error;
        struct unlink_args rm = {.path = scratch};
        error = unlink(p, &rm, &result);
        if (error && error != ENOENT) return error;
    }
    return 0;
}

static int append_job_state(const char **cursor, int disabled) {
    const char *c = *cursor, *e = c;
    while (*e && *e != ',') ++e;
    if (e > c) {
        if (strlcat(policy, "<key>", sizeof(policy)) >= sizeof(policy)) return EINVAL;
        size_t at = strlen(policy);
        if (at + (size_t)(e - c) + 1 >= sizeof(policy)) return EINVAL;
        memcpy(policy + at, c, (size_t)(e - c));
        policy[at + (size_t)(e - c)] = 0;
        if (strlcat(policy, disabled ? "</key><true/>" : "</key><false/>", sizeof(policy)) >= sizeof(policy))
            return EINVAL;
    }
    *cursor = *e ? e + 1 : e;
    return 0;
}

static int append_job(const char **cursor) { return append_job_state(cursor, 1); }

static int job_in_list(const char *list, const char *start, size_t len) {
    for (const char *p = list; *p;) {
        const char *q = p;
        while (*q && *q != ',') ++q;
        if ((size_t)(q - p) == len && !memcmp(p, start, len)) return 1;
        p = *q ? q + 1 : q;
    }
    return 0;
}

int sheng_boot_watchdog_policy(void *process, uint64_t scratch) {
#ifdef KERNEL
    extern void sheng_wait_display_ready(uint32_t timeout_ms) __attribute__((weak_import));
    if (&sheng_wait_display_ready) sheng_wait_display_ready(3000u);
#endif
    proc_t p = process;
    int enabled = 0, error = 0, fd = -1;
    int32_t result = 0;
    PE_parse_boot_argn("disable-watchdogd", &enabled, sizeof(enabled));
    if (!PE_parse_boot_argn("disable-jobs", jobs, sizeof(jobs))) jobs[0] = 0;
    jobs[sizeof(jobs) - 1] = 0;
    if (!PE_parse_boot_argn("enable-jobs", enable_jobs, sizeof(enable_jobs))) enable_jobs[0] = 0;
    enable_jobs[sizeof(enable_jobs) - 1] = 0;
    int lite = 0;
    PE_parse_boot_argn("lite", &lite, sizeof(lite));
    if (lite != 1 && lite != 2) lite = 0;
    int modem = 1;
    PE_parse_boot_argn("modem", &modem, sizeof(modem));
    if (enabled != 1) enabled = 0;
    for (const char *c = enable_jobs; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
              *c == '.' || *c == '-' || *c == ','))
            return EINVAL;
    }
    for (const char *c = jobs; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
              *c == '.' || *c == '-' || *c == ','))
            return EINVAL;
    }
    int setup = 0, reset = 0;
    PE_parse_boot_argn("setup", &setup, sizeof(setup));
    PE_parse_boot_argn("data-reset", &reset, sizeof(reset));
    if (reset == 2) setup = 1;
    if (setup == 1 && (error = sheng_boot_setup_reset(p, scratch))) {
        sheng_watchdog_policy_status = error;
        printf("fuxi setup flags reset failed: %d\n", error);
        return error;
    }
    if (setup == 1) printf("fuxi setup flags reset: Hello page on this boot\n");
    // Ensure /private/var/vm exists on both fresh and existing persistent Data volumes
    // so iOS 27 Memory Freezer (VM_PAGER_FREEZER_WITH_SWAP = 32) can create /private/var/vm/swapfileN.
    const char *vm_dir = "/private/var/vm";
    int vm_dir_error = copyout(vm_dir, scratch, strlen(vm_dir) + 1);
    if (!vm_dir_error) {
        struct mkdir_args vm_md = {.path = scratch, .mode = 0755};
        vm_dir_error = POLICY_CALL("vm swap dir mkdir", mkdir(p, &vm_md, &result));
        if (vm_dir_error == EEXIST) vm_dir_error = 0;
    }
    if (vm_dir_error) {
        printf("fuxi vm swap dir (/private/var/vm) mkdir failed: %d\n", vm_dir_error);
    }
    if (!enabled && !always_disabled_jobs[0] && !jobs[0] && !enable_jobs[0] && !lite && modem != 0) {
        sheng_watchdog_policy_status = 0;
        printf("fuxi launch policy: 0 (no jobs; vm_dir=%d vm_compressor=%u freeze=%d)\n",
            vm_dir_error,
            (&vm_compressor_mode) ? vm_compressor_mode : 0u,
            (&memorystatus_freeze_enabled) ? memorystatus_freeze_enabled : -1);
        return 0;
    }
    policy[0] = 0;
    if (strlcat(policy, policy_head, sizeof(policy)) >= sizeof(policy)) return EINVAL;
    if (enabled && strlcat(policy, policy_watchdogd, sizeof(policy)) >= sizeof(policy)) return EINVAL;
    for (const char *c = always_disabled_jobs; *c;) {
        const char *e = c;
        while (*e && *e != ',') ++e;
        if (e > c && job_in_list(enable_jobs, c, (size_t)(e - c))) {
            c = *e ? e + 1 : e;
            continue;
        }
        if ((error = append_job(&c))) return error;
    }
    if (lite) {
        for (const char *c = lite_jobs; *c;) {
            const char *e = c;
            while (*e && *e != ',') ++e;
            if (e > c && (job_in_list(enable_jobs, c, (size_t)(e - c)) ||
                          job_in_list(always_disabled_jobs, c, (size_t)(e - c)))) {
                c = *e ? e + 1 : e;
                continue;
            }
            if ((error = append_job(&c))) return error;
        }
        // Only disable CommCenter when modem=0 is explicitly requested.
        if (modem == 0 && !job_in_list(enable_jobs, "com.apple.CommCenter", 20)) {
            const char *cc = "com.apple.CommCenter";
            if ((error = append_job(&cc))) return error;
        }
    }
    if (lite == 2) {
        const char *icon_agent = "com.apple.iconservices.iconservicesagent";
        if ((error = append_job(&icon_agent))) return error;
    }
    for (const char *c = jobs; *c;) {
        const char *e = c;
        while (*e && *e != ',') ++e;
        if (e > c && job_in_list(enable_jobs, c, (size_t)(e - c))) {
            c = *e ? e + 1 : e;
            continue;
        }
        if ((error = append_job(&c))) return error;
    }
    for (const char *c = enable_jobs; *c;) {
        if ((error = append_job_state(&c, 0))) return error;
    }
    if (strlcat(policy, policy_tail, sizeof(policy)) >= sizeof(policy)) return EINVAL;

    const char *directory = "/private/var/db/com.apple.xpc.launchd";
    const char *path = "/private/var/db/com.apple.xpc.launchd/disabled.plist";
    if ((error = copyout(directory, scratch, strlen(directory) + 1))) goto done;
    struct mkdir_args md = {.path = scratch, .mode = 0755};
    error = POLICY_CALL("launch policy mkdir", mkdir(p, &md, &result));
    if (error && error != EEXIST) goto done;
    if ((error = copyout(path, scratch, strlen(path) + 1))) goto done;
    struct open_args op = {.path = scratch, .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, .mode = 0644};
    if ((error = POLICY_CALL("launch policy open", open(p, &op, &result)))) goto done;
    fd = result;
    for (size_t sent = 0, total = strlen(policy); sent < total;) {
        size_t piece = total - sent < 0x1f0 ? total - sent : 0x1f0;
        if ((error = copyout(policy + sent, scratch + 0x200, piece))) goto done;
        struct write_args wr = {.fd = fd, .cbuf = scratch + 0x200, .nbyte = piece};
        user_ssize_t written = 0;
        if ((error = POLICY_CALL("launch policy write", write(p, &wr, &written)))) goto done;
        if (written != (user_ssize_t)piece) { error = EIO; goto done; }
        sent += piece;
    }
    struct fchown_args owner = {.fd = fd, .uid = 0, .gid = 0};
    if ((error = POLICY_CALL("launch policy chown", fchown(p, &owner, &result)))) goto done;
    struct fchmod_args mode = {.fd = fd, .mode = 0644};
    if ((error = POLICY_CALL("launch policy chmod", fchmod(p, &mode, &result)))) goto done;
    struct fsync_args sync = {.fd = fd};
    if ((error = POLICY_CALL("launch policy fsync", fsync(p, &sync, &result)))) goto done;
    struct fstat64_args sa = {.fd = fd, .ub = scratch + 0x800};
    struct stat64 st = {0};
    if ((error = POLICY_CALL("launch policy stat", sys_fstat64(p, &sa, &result))) ||
        (error = copyin(sa.ub, &st, sizeof(st))))
        goto done;
    if (st.st_uid != 0 || st.st_gid != 0 || !S_ISREG(st.st_mode) ||
        (st.st_mode & 0777) != 0644 || st.st_size != (off_t)(strlen(policy)))
        error = EINVAL;
done:
    if (fd >= 0) {
        struct close_args cl = {.fd = fd};
        int e = POLICY_CALL("launch policy close", sys_close(p, &cl, &result));
        if (!error) error = e;
    }
    if (!error) {
        const char *marker = "/private/var/db/com.apple.xpc.launchd/disabled.migrated";
        error = copyout(marker, scratch, strlen(marker) + 1);
        if (!error) {
            struct open_args mark = {.path = scratch, .flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, .mode = 0644};
            error = POLICY_CALL("launch policy marker open", open(p, &mark, &result));
            if (!error) {
                struct close_args cl = {.fd = result};
                error = POLICY_CALL("launch policy close", sys_close(p, &cl, &result));
            } else if (error == EEXIST) {
                error = 0;
            }
        }
    }
    sheng_watchdog_policy_status = error;
    printf("fuxi launch policy: %d (disable-watchdogd=%d lite=%d modem=%d vm_dir=%d vm_compressor=%u freeze=%d)\n",
        error, enabled, lite, modem, vm_dir_error,
        (&vm_compressor_mode) ? vm_compressor_mode : 0u,
        (&memorystatus_freeze_enabled) ? memorystatus_freeze_enabled : -1);
    return error;
}
