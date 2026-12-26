// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi, SM8550) persistent UFS boot log (boot argument log=1).
// Writes a bounded 1 MiB FXUFSLOG v2 snapshot (header block 0 + up to 255 blocks of the
// newest XNU msgbuf stream plus display/UBWC/AppSync/Wi-Fi telemetry) into NativeUfs's
// reserved 32 MiB log window at the tail of userdata (isolated from APFS Data).
#include <kern/startup.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/misc_protos.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include <sys/systm.h>
#include <string.h>

struct boot_log_msgbuf {
    int32_t msg_magic;
    int32_t msg_size;
    int32_t msg_bufx;
    int32_t msg_bufr;
    char *msg_bufc;
};
extern struct boot_log_msgbuf *msgbufp;

extern int native_ufs_log_open(uint64_t *first_lba, uint64_t *blocks, const char **why) __attribute__((weak_import));
extern int native_ufs_log_write(uint64_t rel, uint32_t blocks, const void *src) __attribute__((weak_import));
extern int native_ufs_log_sync(void) __attribute__((weak_import));
extern int native_ufs_log_panic(void) __attribute__((weak_import));
extern int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));

extern int boot_reset_probe(char *, unsigned) __attribute__((weak_import));
extern int boot_reset_mark_bootloader(char *, unsigned) __attribute__((weak_import));
extern int boot_reset_watchdog(uint32_t, char *, unsigned) __attribute__((weak_import));
extern void boot_reset_watchdog_stop(void) __attribute__((weak_import));
extern int boot_reset_bootloader(char *, unsigned) __attribute__((weak_import));
extern int boot_reset_wdt_active(void) __attribute__((weak_import));
extern void boot_reset_psci_emergency(void) __attribute__((weak_import));
extern int reboot_kernel(int howto, char *message);

extern volatile int32_t native_dpu9_stats[8] __attribute__((weak_import));
extern volatile uint32_t native_dpu9_ubwc_diag[10] __attribute__((weak_import));
extern volatile int32_t native_dpu9_ubwc_mode __attribute__((weak_import));
extern volatile uint32_t native_legacy_formats[10] __attribute__((weak_import));
extern volatile uint32_t native_legacy_direct[14] __attribute__((weak_import));
extern volatile uint32_t native_legacy_transfer_calls __attribute__((weak_import));
extern volatile uint32_t fuxi_diag_heartbeat[4] __attribute__((weak_import));
extern volatile int32_t native_appsync_sb_stage __attribute__((weak_import));
extern volatile int32_t native_appsync_sb_status __attribute__((weak_import));
extern volatile uint32_t native_wifi_aspm[6] __attribute__((weak_import));
extern volatile int32_t boot_reset_wdt_stats[4] __attribute__((weak_import));
extern volatile uint32_t native_gpu_ifpc[12] __attribute__((weak_import));
extern volatile uint32_t native_gpu_ifpc_last_fail[2] __attribute__((weak_import));
extern volatile int32_t native_backlight_stats[16] __attribute__((weak_import));
extern volatile uint32_t native_gpu_dcvs[15] __attribute__((weak_import));
extern volatile uint32_t native_gpu_fault_irq[8] __attribute__((weak_import));
extern uint32_t native_gpu_restart[4] __attribute__((weak_import));
extern volatile uint32_t native_gpu_irq_masked __attribute__((weak_import));
extern volatile uint32_t armcpu_irq_drain_most __attribute__((weak_import));
extern volatile uint64_t armcpu_spi_storm_count __attribute__((weak_import));
extern volatile uint32_t armcpu_spi_storm_id __attribute__((weak_import));

/* Panic text + 24-frame LR trace populated by UniXNU xnu-panic-screen.c (-DPANIC_TEXT). */
char boot_progress_panic_text[2048];
/* Summary of the previous boot's FXUFSLOG header (telemetry + panic text), read
 * before the new header overwrites block 0 at the same LBA; exported by a
 * read-only sysctl so a reset/panic cause survives reboot. */
char fuxi_ufs_prev_summary[3072];

enum {
    kLogBlock = 4096u,
    kLogMsgFirst = 1u,
    kLogMsgBlocks = 255u,       /* 1,044,480 B msgbuf window */
    kLogEarlyFirst = 256u,      /* immutable early-boot snapshot (+1 MiB) */
    kLogChunkBlocks = 16u,      /* 64 KiB streaming buffer */
    kLogPeriodMs = 2000u,
    kLogVersion = 2u,
};

struct fuxi_ufs_log_hdr {
    char magic[8];              /* "FXUFSLOG" */
    uint32_t version;           /* 2 */
    uint32_t rounds;
    uint64_t first_lba;
    uint64_t window_blocks;
    uint32_t msg_bytes;
    uint32_t errors;
    uint32_t ubwc_mode;
    uint32_t msg_size;
    uint32_t msg_bufx;
    uint32_t msg_wraps;
    int32_t dpu9_stats[8];
    uint32_t dpu9_ubwc_diag[10];
    uint32_t legacy_formats[10];
    int32_t appsync_sb_stage;
    int32_t appsync_sb_status;
    uint32_t wifi_aspm[6];
    uint32_t direct_flips;
    uint32_t transfer_calls;
    uint32_t early_rel;
    uint32_t early_bytes;
    uint32_t early_bufx;
    uint32_t early_wraps;
    uint32_t diag_heartbeat[4];
    int32_t wdt_pings;
    uint32_t gpu_ifpc_diag[5];  /* state, gx_st, retries, fails, irq_drops */
    uint32_t gpu_fault_diag[4]; /* flt_cnt, flt_st, rst_cnt, rst_step */
    uint32_t gpu_irq_masked;
    uint32_t armcpu_irq_drain;
    uint32_t gpu_dcvs[3];       /* level, changes, failed_votes */
    uint32_t armcpu_spi_storm[2]; /* storm_count, last_storm_intid */
    char panic_text[2048];      /* boot_progress_panic_text snapshot */
    uint32_t gpu_ifpc_last_fail[2]; /* (isWrite<<31)|reg, rc */
    int32_t backlight_diag[5];  /* stage, dbv, tx_ok, tx_err, last_rc */
};
_Static_assert(sizeof(struct fuxi_ufs_log_hdr) <= kLogBlock, "FXUFSLOG header exceeds 1 block");

volatile uint32_t boot_log_state;   /* 0 waiting, 1 open, 2 disabled, 3 refused */
volatile uint32_t boot_log_rounds;
volatile uint32_t boot_log_errors;
const char *volatile boot_log_open_refusal = "fuxi: waiting";

static uint64_t gFirstLba;
static uint64_t gWindowBlocks;
static int gOpen;
static int gThreadStarted;
static int32_t gLastBufx = -1;
static int32_t gLastSize = -1;
static uint32_t gWraps;
static int gEarlySaved;
static uint32_t gEarlyBytes;
static uint32_t gEarlyBufx;
static uint32_t gEarlyWraps;

static uint8_t *gHdr;
static uint8_t *gChunk;
static IOLock *gLogLock;
static uint32_t gChunkBytes;
static volatile int gPanicked;

static int gResetArmed;
static int gResetWritable;
static uint32_t gAutoresetSec;
static uint32_t gAutoresetClean = 1u;
static char gResetProbeText[224];
static char gResetMarkText[64];
static char gResetWdtText[128];

static uint64_t fuxi_log_ticks(void) {
    uint64_t value;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(value));
    return value;
}

static void fuxi_clean_reboot_thread(void *arg, wait_result_t wr) {
    (void)arg;
    (void)wr;
    reboot_kernel(0 /* RB_AUTOBOOT */, (char *)"autoreset");
}

// EARLY_BOOT arms PMIC SDAM bootloader-reason and Gunyah WDT only when opt-in
// autoreset=<seconds> (or uefi-watchdog=1) is passed; normal boots stay untouched.
static void fuxi_boot_reset_arm(void) {
    if (__atomic_exchange_n(&gResetArmed, 1, __ATOMIC_ACQ_REL)) return;
    uint32_t autoreset = 0u, inherited = 0u, clean = 1u;
    PE_parse_boot_argn("autoreset", &autoreset, sizeof(autoreset));
    PE_parse_boot_argn("uefi-watchdog", &inherited, sizeof(inherited));
    PE_parse_boot_argn("autoreset-clean", &clean, sizeof(clean));
    gAutoresetSec = autoreset;
    gAutoresetClean = clean ? 1u : 0u;
    if (!autoreset && !inherited) return;
    if (&boot_reset_probe && boot_reset_probe(gResetProbeText, sizeof(gResetProbeText)) == 0) {
        gResetWritable = 1;
        if (autoreset && &boot_reset_mark_bootloader) {
            (void)boot_reset_mark_bootloader(gResetMarkText, sizeof(gResetMarkText));
        }
        if (&boot_reset_watchdog) {
            (void)boot_reset_watchdog(autoreset ? autoreset + 30u : 0u, gResetWdtText, sizeof(gResetWdtText));
        }
    }
}
STARTUP(EARLY_BOOT, STARTUP_RANK_FIRST, fuxi_boot_reset_arm);

static int boot_log_ensure_buffers(void) {
    IOLock *lk = __atomic_load_n(&gLogLock, __ATOMIC_ACQUIRE);
    if (!lk) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) {
            boot_log_state = 3u;
            boot_log_open_refusal = "IOLockAlloc failed";
            return 0;
        }
        IOLock *expected = NULL;
        if (!__atomic_compare_exchange_n(&gLogLock, &expected, fresh, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            IOLockFree(fresh);
            lk = expected;
        } else {
            lk = fresh;
        }
    }
    IOLockLock(lk);
    if (!gHdr) gHdr = (uint8_t *)IOMallocAligned(kLogBlock, kLogBlock);
    if (!gChunk) {
        gChunkBytes = kLogChunkBlocks * kLogBlock;
        gChunk = (uint8_t *)IOMallocAligned(gChunkBytes, kLogBlock);
    }
    const int ok = (gHdr != NULL && gChunk != NULL);
    if (!ok) {
        boot_log_state = 3u;
        boot_log_open_refusal = "IOMallocAligned failed";
    }
    IOLockUnlock(lk);
    return ok;
}

static void boot_log_read_previous(uint64_t first)
{
    if (!&native_ufs_part_read || !gChunk) return;
    if (!native_ufs_part_read(0u, first, 1u, gChunk)) return;
    const struct fuxi_ufs_log_hdr *prev = (const struct fuxi_ufs_log_hdr *)gChunk;
    if (memcmp(prev->magic, "FXUFSLOG", 8) != 0) return;
    static char panic[2049];
    memcpy(panic, prev->panic_text, 2048);
    panic[2048] = '\0';
    for (unsigned i = 0; i < 2048u && panic[i]; ++i) {
        const unsigned char ch = (unsigned char)panic[i];
        if (ch < 0x20u && ch != '\n' && ch != '\t') panic[i] = '?';
    }
    snprintf(fuxi_ufs_prev_summary, sizeof(fuxi_ufs_prev_summary),
             "rounds=%u msg_bytes=%u errs=%u ifpc=%u/%u/%u/%u/%u fault=%u/%u/%u/%u mask=%u dcvs=%u/%u/%u storm=%u/%u ifpc_fail=%#x/%u bl=%d/%d/%d/%d/%d early=%u@%u panic=%s",
             prev->rounds, prev->msg_bytes, prev->errors,
             prev->gpu_ifpc_diag[0], prev->gpu_ifpc_diag[1], prev->gpu_ifpc_diag[2], prev->gpu_ifpc_diag[3], prev->gpu_ifpc_diag[4],
             prev->gpu_fault_diag[0], prev->gpu_fault_diag[1], prev->gpu_fault_diag[2], prev->gpu_fault_diag[3],
             prev->gpu_irq_masked, prev->gpu_dcvs[0], prev->gpu_dcvs[1], prev->gpu_dcvs[2],
             prev->armcpu_spi_storm[0], prev->armcpu_spi_storm[1],
             prev->gpu_ifpc_last_fail[0], prev->gpu_ifpc_last_fail[1],
             prev->backlight_diag[0], prev->backlight_diag[1], prev->backlight_diag[2], prev->backlight_diag[3], prev->backlight_diag[4],
             prev->early_rel, prev->early_bytes, panic);
}

static int boot_log_try_open(void) {
    if (gOpen) return 1;
    uint32_t enabled = 0;
    if (!PE_parse_boot_argn("log", &enabled, sizeof(enabled)) || enabled != 1u) {
        boot_log_state = 2u;
        boot_log_open_refusal = "off";
        return 0;
    }
    if (!&native_ufs_log_open || !&native_ufs_log_write || !&native_ufs_log_sync) {
        boot_log_state = 3u;
        boot_log_open_refusal = "no native_ufs_log symbols";
        return 0;
    }
    uint64_t first = 0, blocks = 0;
    const char *why = "unknown";
    if (!native_ufs_log_open(&first, &blocks, &why)) {
        boot_log_open_refusal = why ? why : "open refused";
        return 0;
    }
    if (blocks < (uint64_t)(kLogMsgFirst + kLogMsgBlocks)) {
        boot_log_state = 3u;
        boot_log_open_refusal = "window too small";
        return 0;
    }
    gFirstLba = first;
    gWindowBlocks = blocks;
    boot_log_read_previous(first);
    gOpen = 1;
    boot_log_state = 1u;
    boot_log_open_refusal = "";
    return 1;
}

static uint32_t boot_log_write_msgbuf_at(uint32_t base_rel, int32_t size, int32_t bufx) {
    const uint32_t max_bytes = kLogMsgBlocks * kLogBlock;
    const uint32_t total = ((uint32_t)size < max_bytes) ? (uint32_t)size : max_bytes;
    const char *ring = msgbufp->msg_bufc;
    uint32_t start = (uint32_t)bufx;
    if ((uint32_t)size > max_bytes) {
        /* Keep the newest max_bytes ending at bufx. */
        start = ((uint32_t)bufx + (uint32_t)size - max_bytes) % (uint32_t)size;
    }

    uint32_t written = 0u;
    uint32_t rel = base_rel;
    while (written < total) {
        const uint32_t remain = total - written;
        const uint32_t chunk_bytes = remain < gChunkBytes ? remain : gChunkBytes;
        const uint32_t chunk_blocks = (chunk_bytes + kLogBlock - 1u) / kLogBlock;
        const uint32_t padded = chunk_blocks * kLogBlock;
        for (uint32_t i = 0; i < chunk_bytes; ++i) {
            gChunk[i] = (uint8_t)ring[(start + written + i) % (uint32_t)size];
        }
        if (padded > chunk_bytes) {
            memset(gChunk + chunk_bytes, 0, padded - chunk_bytes);
        }
        if (!native_ufs_log_write(rel, chunk_blocks, gChunk)) {
            boot_log_errors++;
            printf("[fuxi-boot-log] write failed rel=%u blocks=%u errs=%u\n", rel, chunk_blocks, boot_log_errors);
            break;
        }
        written += chunk_bytes;
        rel += chunk_blocks;
    }
    return written;
}

static uint32_t boot_log_write_msgbuf(int32_t *out_size, int32_t *out_bufx) {
    struct boot_log_msgbuf *m = msgbufp;
    if (!m || !m->msg_bufc || m->msg_size <= 0) {
        *out_size = 0;
        *out_bufx = 0;
        return 0u;
    }
    const int32_t size = m->msg_size;
    int32_t bufx = m->msg_bufx;
    if (bufx < 0 || bufx >= size) bufx = 0;
    if (gLastBufx >= 0 && bufx < gLastBufx) gWraps++;
    *out_size = size;
    *out_bufx = bufx;

    const uint32_t max_bytes = kLogMsgBlocks * kLogBlock;
    const uint32_t total = ((uint32_t)size < max_bytes) ? (uint32_t)size : max_bytes;
    /* Only re-write msgbuf blocks when new bytes arrived (still always write header). */
    if (bufx == gLastBufx && size == gLastSize) return total;

    /* Keep updating early snapshot at rel=256 until msgbuf nears wrap (>= 96 KiB) or wraps once. */
    if (!gEarlySaved && gWindowBlocks >= (uint64_t)(kLogEarlyFirst + kLogMsgBlocks)) {
        gEarlyBytes = boot_log_write_msgbuf_at(kLogEarlyFirst, size, bufx);
        gEarlyBufx = (uint32_t)bufx;
        gEarlyWraps = gWraps;
        if (gWraps > 0u || (uint32_t)bufx >= 96u * 1024u) {
            gEarlySaved = 1;
        }
    }

    const uint32_t written = boot_log_write_msgbuf_at(kLogMsgFirst, size, bufx);
    gLastBufx = bufx;
    gLastSize = size;
    return written;
}

static void boot_log_flush_round(void) {
    if (!boot_log_ensure_buffers()) return;
    IOLockLock(gLogLock);
    if (!boot_log_try_open()) {
        IOLockUnlock(gLogLock);
        return;
    }
    int32_t msg_size = 0, msg_bufx = 0;
    const uint32_t msg_bytes = boot_log_write_msgbuf(&msg_size, &msg_bufx);

    memset(gHdr, 0, kLogBlock);
    struct fuxi_ufs_log_hdr *h = (struct fuxi_ufs_log_hdr *)gHdr;
    memcpy(h->magic, "FXUFSLOG", 8);
    h->version = kLogVersion;
    h->rounds = boot_log_rounds + 1u;
    h->first_lba = gFirstLba;
    h->window_blocks = gWindowBlocks;
    h->msg_bytes = msg_bytes;
    h->errors = boot_log_errors;
    h->ubwc_mode = &native_dpu9_ubwc_mode ? (uint32_t)native_dpu9_ubwc_mode : 0u;
    h->msg_size = (uint32_t)msg_size;
    h->msg_bufx = (uint32_t)msg_bufx;
    h->msg_wraps = gWraps;
    if (&native_dpu9_stats) {
        for (unsigned i = 0; i < 8u; ++i) h->dpu9_stats[i] = native_dpu9_stats[i];
    }
    if (&native_dpu9_ubwc_diag) {
        for (unsigned i = 0; i < 10u; ++i) h->dpu9_ubwc_diag[i] = native_dpu9_ubwc_diag[i];
    }
    if (&native_legacy_formats) {
        for (unsigned i = 0; i < 10u; ++i) h->legacy_formats[i] = native_legacy_formats[i];
    }
    h->appsync_sb_stage = &native_appsync_sb_stage ? native_appsync_sb_stage : -1;
    h->appsync_sb_status = &native_appsync_sb_status ? native_appsync_sb_status : -1;
    if (&native_wifi_aspm) {
        for (unsigned i = 0; i < 6u; ++i) h->wifi_aspm[i] = native_wifi_aspm[i];
    }
    h->direct_flips = &native_legacy_direct ? native_legacy_direct[0] : 0u;
    h->transfer_calls = &native_legacy_transfer_calls ? native_legacy_transfer_calls : 0u;
    h->early_rel = gEarlySaved ? kLogEarlyFirst : 0u;
    h->early_bytes = gEarlyBytes;
    h->early_bufx = gEarlyBufx;
    h->early_wraps = gEarlyWraps;
    if (&fuxi_diag_heartbeat) {
        for (unsigned i = 0; i < 4u; ++i) h->diag_heartbeat[i] = fuxi_diag_heartbeat[i];
    }
    h->wdt_pings = &boot_reset_wdt_stats ? boot_reset_wdt_stats[3] : -1;
    if (&native_gpu_ifpc) {
        h->gpu_ifpc_diag[0] = native_gpu_ifpc[1];
        h->gpu_ifpc_diag[1] = native_gpu_ifpc[2];
        h->gpu_ifpc_diag[2] = native_gpu_ifpc[6];
        h->gpu_ifpc_diag[3] = native_gpu_ifpc[7];
        h->gpu_ifpc_diag[4] = native_gpu_ifpc[8];
    }
    if (&native_gpu_fault_irq) {
        h->gpu_fault_diag[0] = native_gpu_fault_irq[0];
        h->gpu_fault_diag[1] = native_gpu_fault_irq[1];
    }
    if (&native_gpu_restart) {
        h->gpu_fault_diag[2] = native_gpu_restart[0];
        h->gpu_fault_diag[3] = native_gpu_restart[1];
    }
    h->gpu_irq_masked = &native_gpu_irq_masked ? native_gpu_irq_masked : 0u;
    h->armcpu_irq_drain = &armcpu_irq_drain_most ? armcpu_irq_drain_most : 0u;
    if (&native_gpu_dcvs) {
        h->gpu_dcvs[0] = native_gpu_dcvs[1];
        h->gpu_dcvs[1] = native_gpu_dcvs[2];
        h->gpu_dcvs[2] = native_gpu_dcvs[3];
    }
    if (&armcpu_spi_storm_count) h->armcpu_spi_storm[0] = (uint32_t)armcpu_spi_storm_count;
    if (&armcpu_spi_storm_id) h->armcpu_spi_storm[1] = armcpu_spi_storm_id;
    if (boot_progress_panic_text[0]) {
        memcpy(h->panic_text, boot_progress_panic_text, sizeof(h->panic_text));
        h->panic_text[sizeof(h->panic_text) - 1u] = '\0';
    }
    if (&native_gpu_ifpc_last_fail) {
        h->gpu_ifpc_last_fail[0] = native_gpu_ifpc_last_fail[0];
        h->gpu_ifpc_last_fail[1] = native_gpu_ifpc_last_fail[1];
    }
    if (&native_backlight_stats) {
        h->backlight_diag[0] = native_backlight_stats[0];
        h->backlight_diag[1] = native_backlight_stats[2];
        h->backlight_diag[2] = native_backlight_stats[7];
        h->backlight_diag[3] = native_backlight_stats[8];
        h->backlight_diag[4] = native_backlight_stats[9];
    }

    if (native_ufs_log_write(0u, 1u, gHdr) && native_ufs_log_sync()) {
        boot_log_rounds++;
        if (boot_log_rounds == 1u || boot_log_rounds == 3u) {
            printf("[fuxi-boot-log] round=%u lba=%llu msg_bufx=%u errs=%u\n",
                   boot_log_rounds, (unsigned long long)gFirstLba, (unsigned)msg_bufx, boot_log_errors);
        }
    } else {
        boot_log_errors++;
        printf("[fuxi-boot-log] header/sync failed round=%u errs=%u\n", boot_log_rounds + 1u, boot_log_errors);
    }
    IOLockUnlock(gLogLock);
}

static void fuxi_boot_log_thread(void *arg, wait_result_t wr) {
    (void)arg;
    (void)wr;
    thread_set_thread_name(current_thread(), "fuxi-boot-log");
    fuxi_boot_reset_arm();
    uint64_t freq = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    if (!freq) freq = 19200000ULL;
    const uint64_t startTicks = fuxi_log_ticks();
    int resetLogged = 0;
    int panicLogged = 0;
    int cleanTried = 0;
    int hardTried = 0;
    for (;;) {
        if (__atomic_load_n(&gPanicked, __ATOMIC_ACQUIRE)) return;
        if (!panicLogged && boot_progress_panic_text[0]) {
            panicLogged = 1;
            printf("[fuxi-panic] %.2047s\n", boot_progress_panic_text);
        }
        boot_log_flush_round();
        if (boot_log_state == 2u) return;
        if (!resetLogged && boot_log_rounds >= 1u && gResetProbeText[0]) {
            resetLogged = 1;
            printf("[fuxi-reset] %s\n", gResetProbeText);
            if (gResetMarkText[0]) printf("[fuxi-reset] %s\n", gResetMarkText);
            if (gResetWdtText[0]) printf("[fuxi-reset] %s\n", gResetWdtText);
        }
        if (gAutoresetSec > 0u && gResetWritable) {
            const uint32_t now = (uint32_t)((fuxi_log_ticks() - startTicks) / freq);
            if (now >= gAutoresetSec && gAutoresetClean && !cleanTried) {
                cleanTried = 1;
                printf("[fuxi-reset] autoreset orderly reboot at %us (target=%us)\n", now, gAutoresetSec);
                boot_log_flush_round();
                thread_t rthr = THREAD_NULL;
                if (kernel_thread_start(fuxi_clean_reboot_thread, NULL, &rthr) == KERN_SUCCESS && rthr) {
                    thread_deallocate(rthr);
                }
            }
            if (now >= gAutoresetSec + (gAutoresetClean ? 35u : 0u) && !hardTried) {
                hardTried = 1;
                printf("[fuxi-reset] autoreset direct bootloader reset at %us\n", now);
                boot_log_flush_round();
                if (&boot_reset_bootloader) {
                    char rbuf[96];
                    int rc = boot_reset_bootloader(rbuf, sizeof(rbuf));
                    printf("[fuxi-reset] %s (rc=%d)\n", rbuf, rc);
                    boot_log_flush_round();
                }
            }
        }
        for (unsigned tick = 0; tick < 10u; ++tick) {
            IOSleep(kLogPeriodMs / 10u);
            if (!panicLogged && boot_progress_panic_text[0]) break;
        }
    }
}

static void fuxi_boot_log_start(void) {
    if (__atomic_exchange_n(&gThreadStarted, 1, __ATOMIC_ACQ_REL)) return;
    thread_t thr = THREAD_NULL;
    if (kernel_thread_start_priority(fuxi_boot_log_thread, NULL, BASEPRI_KERNEL, &thr) == KERN_SUCCESS && thr) {
        thread_deallocate(thr);
    } else {
        __atomic_store_n(&gThreadStarted, 0, __ATOMIC_RELEASE);
    }
}

void boot_log_tick(unsigned now) {
    (void)now;
    fuxi_boot_log_start();
}

void boot_log_startup_result(const char *stage, int result) {
    (void)stage;
    (void)result;
    fuxi_boot_log_start();
}

void boot_log_flush_now(void) {
    if (__atomic_load_n(&gPanicked, __ATOMIC_ACQUIRE) || ml_at_interrupt_context()) return;
    boot_log_flush_round();
}

void boot_log_panic_flush(void) {
    if (&boot_reset_watchdog_stop) boot_reset_watchdog_stop();
    if (__atomic_exchange_n(&gPanicked, 1, __ATOMIC_ACQ_REL)) return;
    if (gOpen && gHdr && gChunk && &native_ufs_log_panic && native_ufs_log_panic()) {
        int32_t msg_size = 0, msg_bufx = 0;
        const uint32_t msg_bytes = boot_log_write_msgbuf(&msg_size, &msg_bufx);
        struct fuxi_ufs_log_hdr *h = (struct fuxi_ufs_log_hdr *)gHdr;
        h->rounds = boot_log_rounds + 1u;
        h->msg_bytes = msg_bytes;
        h->msg_size = (uint32_t)msg_size;
        h->msg_bufx = (uint32_t)msg_bufx;
        h->msg_wraps = gWraps;
        if (boot_progress_panic_text[0]) {
            memcpy(h->panic_text, boot_progress_panic_text, sizeof(h->panic_text));
            h->panic_text[sizeof(h->panic_text) - 1u] = '\0';
        }
        (void)native_ufs_log_write(0u, 1u, gHdr);
        (void)native_ufs_log_sync();
    }
    if (gAutoresetSec > 0u && gResetWritable &&
        (!&boot_reset_wdt_active || !boot_reset_wdt_active()) &&
        &boot_reset_psci_emergency) {
        boot_reset_psci_emergency();
    }
}
