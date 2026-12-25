// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi, SM8550) PMIC SDAM bootloader-reason mark, Gunyah hypervisor watchdog,
// and PSCI SYSTEM_RESET control (verified against MiCode qcom-reboot-reason.c and live fuxi DT:
// spmi@c42d000 core=0xc400000 cnfg=0xc42d000 obsrvr=0xc440000 chnls=0xc500000 ee=0,
// pmk8550@0/sdam@7100/restart@48 bits=<1 7> bootloader=0x02, hypervisor/qcom,gh-watchdog).
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <string.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/sched.h>
#include <pexpert/pexpert.h>
#include "BootResetCore.h"

enum {
    SpmiCore = 0xc400000,
    SpmiCoreSize = 0x3000,
    SpmiObsrvr = 0xc440000,
    SpmiChnls = 0xc500000,
    SpmiCnfg = 0xc42d000,
    SpmiCnfgSize = 0x4000,
};

enum {
    PsciVersion = 0x84000000u,
    PsciFeatures = 0x8400000au,
    PsciSystemReset = 0x84000009u,
    PsciSystemReset2_32 = 0x84000012u,
    PsciSystemReset2_64 = 0xc4000012u,
};

static uint64_t boot_reset_page_size(void) { return (uint64_t)PAGE_SIZE; }

static uint64_t boot_reset_page_round(uint64_t size) {
    const uint64_t mask = boot_reset_page_size() - 1u;
    return (size + mask) & ~mask;
}

static uint64_t smc2(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t *r2) {
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = 0;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     :
                     : "memory", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
                       "x12", "x13", "x14", "x15", "x16", "x17");
    if (r2) *r2 = x2;
    return x0;
}

static uint64_t psci(uint64_t fid, uint64_t a1) {
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = 0;
    register uint64_t x3 __asm__("x3") = 0;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     :
                     : "memory", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
                       "x12", "x13", "x14", "x15", "x16", "x17");
    return x0;
}

extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, uint32_t flags);

static volatile uint32_t *map_io(uint64_t phys, uint64_t size) {
    return (volatile uint32_t *)ml_io_map_unmappable((vm_offset_t)phys, (vm_size_t)size, 7);
}

struct reset_maps {
    struct br_arbiter a;
    struct br_found f;
    volatile uint32_t *core_map, *cnfg_map, *obs, *chn;
    uint64_t core_size, cnfg_size, obs_size, chn_size;
    int find;
};

static void unmap_all(struct reset_maps *m) {
    if (m->core_map) ml_io_unmap((vm_offset_t)m->core_map, (vm_size_t)m->core_size);
    if (m->cnfg_map) ml_io_unmap((vm_offset_t)m->cnfg_map, (vm_size_t)m->cnfg_size);
    if (m->obs) ml_io_unmap((vm_offset_t)m->obs, (vm_size_t)m->obs_size);
    if (m->chn) ml_io_unmap((vm_offset_t)m->chn, (vm_size_t)m->chn_size);
    memset(m, 0, sizeof *m);
}

static int open_maps(struct reset_maps *m, int want_write) {
    const uint64_t mask = boot_reset_page_size() - 1u;
    const uint64_t cnfg_off = (uint64_t)SpmiCnfg & mask;
    const uint64_t cnfg_base = (uint64_t)SpmiCnfg & ~mask;
    memset(m, 0, sizeof *m);
    m->find = -1;
    m->a.ee = 0;
    m->core_size = boot_reset_page_round(SpmiCoreSize);
    m->cnfg_size = boot_reset_page_round(cnfg_off + SpmiCnfgSize);
    m->core_map = map_io(SpmiCore, m->core_size);
    m->cnfg_map = map_io(cnfg_base, m->cnfg_size);
    if (!m->core_map || !m->cnfg_map) return 1;
    m->a.core = m->core_map;
    m->a.cnfg = (volatile uint32_t *)((volatile uint8_t *)m->cnfg_map + cnfg_off);
    m->find = br_find(&m->a, &m->f);
    if (m->find) return 2;
    m->obs_size = boot_reset_page_round((uint64_t)BR_OBS_APID_STRIDE * ((uint64_t)m->f.apid + 1u));
    m->obs = map_io(SpmiObsrvr, m->obs_size);
    if (!m->obs) return 3;
    if (want_write) {
        m->chn_size = boot_reset_page_round((uint64_t)BR_CHNL_APID_STRIDE * ((uint64_t)m->f.apid + 1u));
        m->chn = map_io(SpmiChnls, m->chn_size);
        if (!m->chn) return 4;
    }
    return 0;
}

int boot_reset_probe(char *text, unsigned cap) {
    const uint64_t ver = psci(PsciVersion, 0);
    const int64_t f_reset = (int64_t)psci(PsciFeatures, PsciSystemReset);
    const int64_t f2_32 = (int64_t)psci(PsciFeatures, PsciSystemReset2_32);
    const int64_t f2_64 = (int64_t)psci(PsciFeatures, PsciSystemReset2_64);
    struct reset_maps m;
    uint8_t cell = 0xff;
    int open_rc = open_maps(&m, 0), read_rc = -1;
    if (!open_rc) read_rc = br_read8(m.obs, &m.a, m.f.apid, BR_REBOOT_CELL, &cell);
    const int writable = !open_rc && !read_rc && m.f.owner == m.a.ee;
    if (text && cap) {
        snprintf(text, cap,
                 "psci v%x reset=%lld reset2_32=%lld reset2_64=%lld | spmi v%08x apids=%u open=%d find=%d apid=%d owner=%d sdam48=%02x read=%d ok=%d",
                 (unsigned)ver, (long long)f_reset, (long long)f2_32, (long long)f2_64,
                 m.a.core ? m.f.version : 0u, m.a.core ? m.f.apids : 0u, open_rc, m.find,
                 m.find ? -1 : m.f.apid, m.find ? -1 : m.f.owner, cell, read_rc, writable);
    }
    unmap_all(&m);
    return writable ? 0 : 1;
}

int boot_reset_mark_bootloader(char *text, unsigned cap) {
    struct reset_maps m;
    uint8_t before = 0xff, after = 0xff;
    int rc = open_maps(&m, 1);
    if (rc) {
        if (text && cap) snprintf(text, cap, "mark refused: open=%d find=%d", rc, m.find);
        unmap_all(&m);
        return rc;
    }
    if (m.f.owner != m.a.ee) {
        if (text && cap) snprintf(text, cap, "mark refused: apid %d is owned by EE %d", m.f.apid, m.f.owner);
        unmap_all(&m);
        return 5;
    }
    rc = br_set_bootloader(m.obs, m.chn, &m.a, m.f.apid, &before, &after);
    if (text && cap) snprintf(text, cap, "mark: cell %02x -> %02x rc=%d", before, after, rc);
    unmap_all(&m);
    return rc ? 10 + rc : 0;
}

_Static_assert(BR_WDT_TIMEOUT_MS <= 32000, "Gunyah watchdog timeout exceeds the hypervisor limit");

volatile int32_t boot_reset_wdt_stats[4];   // [0] status, [1] set-time/ping, [2] enable, [3] pings sent
volatile int32_t boot_reset_wdt_sleep[3];   // [0] suspended, [1] resumed, [2] last control rc
static uint32_t wdt_deadline;
static unsigned wdt_stopped;
static unsigned wdt_pinging;
static unsigned wdt_sleep_off;

void boot_reset_watchdog_stop(void) {
    __atomic_store_n(&wdt_stopped, 1u, __ATOMIC_RELEASE);
}

int boot_reset_wdt_active(void) {
    return __atomic_load_n(&wdt_pinging, __ATOMIC_ACQUIRE) ? 1 : 0;
}

static uint64_t watchdog_ticks(void) {
    uint64_t value;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(value));
    return value;
}

static void wdt_thread(void *arg, wait_result_t wr) {
    (void)arg;
    (void)wr;
    thread_set_thread_name(current_thread(), "boot_watchdog");
    uint64_t f = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    if (!f) f = 19200000;
    const uint64_t start = watchdog_ticks();
    __atomic_store_n(&wdt_pinging, 1u, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&wdt_stopped, __ATOMIC_ACQUIRE) &&
           (!wdt_deadline || (watchdog_ticks() - start) / f < wdt_deadline)) {
        smc2(BR_WDT_PING, 0, 0, NULL);
        boot_reset_wdt_stats[3] = boot_reset_wdt_stats[3] + 1;
        IOSleep(10000);
    }
    __atomic_store_n(&wdt_pinging, 0u, __ATOMIC_RELEASE);
}

void boot_reset_watchdog_ping(void) {
    if (!__atomic_load_n(&wdt_pinging, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&wdt_stopped, __ATOMIC_ACQUIRE)) {
        return;
    }
    smc2(BR_WDT_PING, 0, 0, NULL);
    boot_reset_wdt_stats[3] = boot_reset_wdt_stats[3] + 1;
}

int boot_reset_watchdog_sleep_suspend(void) {
    if (!__atomic_load_n(&wdt_pinging, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&wdt_stopped, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    const int32_t rc = (int32_t)smc2(BR_WDT_CONTROL, BR_WDT_DISABLE, 0, NULL);
    boot_reset_wdt_sleep[2] = rc;
    if (rc != 0) return rc;
    wdt_sleep_off = 1u;
    boot_reset_wdt_sleep[0] = boot_reset_wdt_sleep[0] + 1;
    return 0;
}

void boot_reset_watchdog_sleep_resume(void) {
    if (!wdt_sleep_off) return;
    wdt_sleep_off = 0u;
    boot_reset_wdt_sleep[2] = (int32_t)smc2(BR_WDT_CONTROL, BR_WDT_ENABLE, 0, NULL);
    smc2(BR_WDT_PING, 0, 0, NULL);
    boot_reset_wdt_sleep[1] = boot_reset_wdt_sleep[1] + 1;
}

int boot_reset_watchdog(uint32_t deadline, char *text, unsigned cap) {
    uint64_t since = 0;
    const int64_t status = (int64_t)smc2(BR_WDT_STATUS, 0, 0, &since);
    boot_reset_wdt_stats[0] = (int32_t)status;
    if (status != 0) {
        if (text && cap) snprintf(text, cap, "watchdog: status %lld, not armed", (long long)status);
        return 1;
    }
    uint32_t inherited = 0;
    PE_parse_boot_argn("uefi-watchdog", &inherited, sizeof inherited);
    if (inherited) {
        boot_reset_wdt_stats[1] = (int32_t)smc2(BR_WDT_PING, 0, 0, NULL);
    } else {
        smc2(BR_WDT_CONTROL, BR_WDT_DISABLE, 0, NULL);
        boot_reset_wdt_stats[1] = (int32_t)smc2(BR_WDT_SET_TIME, BR_WDT_TIMEOUT_MS, BR_WDT_TIMEOUT_MS, NULL);
    }
    if (boot_reset_wdt_stats[1]) {
        if (text && cap) snprintf(text, cap, "watchdog: prepare %d", boot_reset_wdt_stats[1]);
        return 2;
    }
    boot_reset_wdt_stats[2] = inherited ? 0 : (int32_t)smc2(BR_WDT_CONTROL, BR_WDT_ENABLE, 0, NULL);
    if (boot_reset_wdt_stats[2]) {
        if (text && cap) snprintf(text, cap, "watchdog: enable %d", boot_reset_wdt_stats[2]);
        return 4;
    }
    smc2(BR_WDT_PING, 0, 0, NULL);
    wdt_deadline = deadline;
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start_priority(wdt_thread, NULL, MAXPRI_KERNEL, &thread) != KERN_SUCCESS) {
        if (text && cap) snprintf(text, cap, "watchdog: no thread");
        return 3;
    }
    thread_deallocate(thread);
    if (text && cap) {
        snprintf(text, cap, "watchdog: armed=1 inherited=%u timeout=%u ms deadline=%us last-ping=%llu ms",
                 inherited, BR_WDT_TIMEOUT_MS, deadline, (unsigned long long)since);
    }
    return 0;
}

int boot_reset_bootloader(char *text, unsigned cap) {
    struct reset_maps m;
    uint8_t before = 0xff, after = 0xff;
    int rc = open_maps(&m, 1);
    if (rc) {
        if (text && cap) snprintf(text, cap, "reset refused: open=%d find=%d", rc, m.find);
        unmap_all(&m);
        return rc;
    }
    if (m.f.owner != m.a.ee) {
        if (text && cap) snprintf(text, cap, "reset refused: apid %d is owned by EE %d", m.f.apid, m.f.owner);
        unmap_all(&m);
        return 5;
    }
    rc = br_set_bootloader(m.obs, m.chn, &m.a, m.f.apid, &before, &after);
    if (text && cap) snprintf(text, cap, "reset: cell %02x -> %02x rc=%d", before, after, rc);
    unmap_all(&m);
    if (rc) return 10 + rc;
    psci(PsciSystemReset, 0);
    return 99;
}

void boot_reset_psci_emergency(void) {
    psci(PsciSystemReset, 0);
}
