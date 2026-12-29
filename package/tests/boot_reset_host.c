// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan test for BootResetCore.h against a software model of SM8550 SPMI PMIC arbiter v7.
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "BootResetCore.h"

static volatile uint32_t core[0x3000 / 4], cnfg[0x4000 / 4];
static volatile uint32_t obs[0x8000 / 4];
static volatile uint32_t chn[0x1000 * 64 / 4];
static volatile int running, stop, deny_writes, fail_reads;
static uint8_t sdam[256];
static unsigned writes_seen, reads_seen;
static int wrote_apid = -1;

static void serve(volatile uint32_t *ch, int is_write, int apid) {
    uint32_t cmd = ch[BR_CMD / 4];
    if (!cmd && !(ch[BR_STATUS / 4] & 0x100)) return;
    if (ch[BR_STATUS / 4] & 0x100) return;
    ch[BR_STATUS / 4] |= 0x100;
    uint8_t op = cmd >> 27, addr = (cmd >> 4) & 0xff;
    if (is_write) {
        assert(op == BR_OP_EXT_WRITEL && (cmd & 7) == 0);
        wrote_apid = apid;
        ++writes_seen;
        if (deny_writes) {
            ch[BR_STATUS / 4] |= BR_STATUS_DONE | (1u << 2);
            return;
        }
        sdam[addr] = (uint8_t)ch[BR_WDATA0 / 4];
    } else {
        assert(op == BR_OP_EXT_READL && (cmd & 7) == 0);
        ++reads_seen;
        if (fail_reads) {
            ch[BR_STATUS / 4] |= BR_STATUS_DONE | (1u << 1);
            return;
        }
        ch[BR_RDATA0 / 4] = sdam[addr];
    }
    ch[BR_STATUS / 4] |= BR_STATUS_DONE;
}

static void *device(void *arg) {
    (void)arg;
    running = 1;
    while (!stop) {
        for (int apid = 0; apid < 64; ++apid) {
            serve(&obs[(0x20 * apid) / 4], 0, apid);
            serve(&chn[(0x1000 * apid) / 4], 1, apid);
        }
        sched_yield();
    }
    return NULL;
}

// Returns once the device runs: the poll loop under test can end before a new thread gets a CPU.
static void start_device(pthread_t *t) {
    running = 0;
    assert(pthread_create(t, NULL, device, NULL) == 0);
    while (!running) sched_yield();
}

static void rearm(void) {
    for (int apid = 0; apid < 64; ++apid) {
        obs[(0x20 * apid) / 4 + 2] = 0;
        chn[(0x1000 * apid) / 4 + 2] = 0;
    }
}

static void setup(uint32_t version, int apids) {
    memset((void *)core, 0, sizeof core);
    memset((void *)cnfg, 0, sizeof cnfg);
    memset((void *)obs, 0, sizeof obs);
    memset((void *)chn, 0, sizeof chn);
    core[0] = version;
    core[BR_FEATURES / 4] = (uint32_t)apids;
    core[(BR_APID_MAP + 4 * 3) / 4] = (0x070u << 8) | 1u; cnfg[3] = 0;
    core[(BR_APID_MAP + 4 * 5) / 4] = (BR_SDAM_PPID << 8) | 1u; cnfg[5] = 1;
    core[(BR_APID_MAP + 4 * 7) / 4] = (BR_SDAM_PPID << 8) | 1u | (1u << 24); cnfg[7] = 0;
    core[(BR_APID_MAP + 4 * 9) / 4] = (BR_SDAM_PPID << 8) | 1u; cnfg[9] = 2;
    memset(sdam, 0, sizeof sdam);
    sdam[BR_REBOOT_CELL] = 0x03;
    sdam[0x47] = 0xaa;
    sdam[0x49] = 0xbb;
    deny_writes = fail_reads = 0;
    writes_seen = reads_seen = 0;
    wrote_apid = -1;
}

int main(void) {
    pthread_t t;
    struct br_arbiter a = { core, cnfg, 0 };
    struct br_found f;
    uint8_t before = 0, after = 0, v = 0;

    assert(BR_WDT_CONTROL == 0x86000005u);
    assert(BR_WDT_STATUS == 0x86000006u);
    assert(BR_WDT_PING == 0x86000007u);
    assert(BR_WDT_SET_TIME == 0x86000008u);
    assert(BR_WDT_TIMEOUT_MS == 30000);

    setup(0x70000001u, 40);
    assert(br_find(&a, &f) == 0 && f.apid == 7 && f.owner == 0);
    setup(0x60000000u, 40); assert(br_find(&a, &f) == 1);
    setup(0x80000000u, 40); assert(br_find(&a, &f) == 1);
    setup(0x70000001u, 0);  assert(br_find(&a, &f) == 2);

    setup(0x70000001u, 40); assert(br_find(&a, &f) == 0);
    start_device(&t);
    rearm(); assert(br_read8(obs, &a, f.apid, BR_REBOOT_CELL, &before) == 0 && before == 0x03);
    rearm(); chn[(0x1000 * f.apid) / 4] = 0;
    assert(br_write8(chn, f.apid, BR_REBOOT_CELL,
                     (uint8_t)((before & ~BR_REBOOT_MASK) | (BR_REBOOT_BOOTLOADER << BR_REBOOT_SHIFT))) == 0);
    assert(sdam[BR_REBOOT_CELL] == 0x05 && sdam[0x47] == 0xaa && sdam[0x49] == 0xbb &&
           wrote_apid == 7 && writes_seen == 1);
    rearm(); assert(br_read8(obs, &a, f.apid, BR_REBOOT_CELL, &after) == 0 && after == 0x05);
    stop = 1; pthread_join(t, NULL); stop = 0;

    setup(0x70000001u, 40); assert(br_find(&a, &f) == 0); deny_writes = 1;
    start_device(&t);
    rearm(); assert(br_write8(chn, f.apid, BR_REBOOT_CELL, 0x05) == 2 && sdam[BR_REBOOT_CELL] == 0x03);
    fail_reads = 1; rearm(); assert(br_read8(obs, &a, f.apid, BR_REBOOT_CELL, &v) == 2);
    stop = 1; pthread_join(t, NULL);

    setup(0x70000001u, 40); assert(br_find(&a, &f) == 0);
    assert(br_read8(obs, &a, f.apid, BR_REBOOT_CELL, &v) == 1);
    printf("PASS: boot_reset_host (SM8550 SPMI v7 SDAM48 + Gunyah WDT constants)\n");
    return 0;
}
