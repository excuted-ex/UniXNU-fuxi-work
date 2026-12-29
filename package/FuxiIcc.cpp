// SPDX-License-Identifier: GPL-2.0-only
// Bandwidth votes on the SM8550 buses. The rules are those of the stock kernel (MiCode Xiaomi_Kernel_OpenSource, branch fuxi-t-oss);
// each function names the one it follows:
//   core.c     drivers/interconnect/core.c              paths, requests, aggregation per node
//   icc-rpmh.c drivers/interconnect/qcom/icc-rpmh.c     buckets, keepalive votes of the boot phase, end of the boot phase
//   voter.c    drivers/interconnect/qcom/bcm-voter.c    votes per bus clock manager, order, commit and wait bits, sleep and wake sets
//   rpmh.c, rsc.c  drivers/soc/qcom/rpmh.c, rpmh-rsc.c  transfers and the sleep and wake TCSs
// The topology is FuxiIccKalama.h. gIccLock stands for both icc_lock and the voter's lock: there is one voter, so every commit
// happens inside a call that holds icc_lock.
//
// Active votes go through TCS 2 of the RSC under sm8550_apps_smmu_lock, which the other drivers of this TCS also hold. TCS 2's
// interrupt stays masked (AdspProbe.cpp handles the RSC's interrupt line for TCS 1 alone), so the end of a transfer is polled.
//
// Boot-args: `fuxi-icc=0` leaves every vote as the boot loader set it. `fuxi-icc=1`, the default, leaves MM0, the display's way to
// memory, at the boot loader's vote until the camera asks for bandwidth there; `fuxi-icc=2` votes MM0 from the start as stock does.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include "AppsSmmuLock.h"
#define FUXI_ICC_API
#include "FuxiIcc.h"
extern "C" {
#include "QcomRpmh.h"
}
#ifdef __APPLE__
#define FUXI_ICC_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define FUXI_ICC_RO_CONST
#endif
#include "FuxiIccKalama.h"

namespace {
enum { kAmc, kWake, kSleep, kBuckets };          // QCOM_ICC_BUCKET_*
constexpr uint32_t kVoteMask = 0x3fff;           // tcs.h BCM_TCS_CMD_VOTE_MASK
constexpr uint32_t kInitVote = 16000;            // voter.c bcm_aggregate
constexpr unsigned kMaxPayload = 16;             // tcs.h MAX_RPMH_PAYLOAD
constexpr unsigned kMaxHops = 16, kMaxPaths = 48;
constexpr uint32_t kTcsWait = FUXI_ICC_TAG_ACTIVE_ONLY;   // voter.c qcom_icc_bcm_voter_probe: the default without qcom,tcs-wait

constexpr uint64_t kRscBase = 0x17a20000, kRscSize = 0x10000;
constexpr uint64_t kCmdDbBase = 0x81c60000, kCmdDbSize = 0x20000;
constexpr uint32_t kTcsBlock = 0xd00, kPrntChldConfig = 0x0c;
constexpr unsigned kActiveTcs = 2;
// apps_rsc drv@2 channel@0 qcom,tcs-config <2 3>,<0 2>,<1 2>,<3 0>,<4 1> (kalama.dtsi): TCS 0 to 2 active, 3 and 4 sleep, 5 and 6
// wake, 7 the fast path.
constexpr unsigned kActiveTcss = 3, kFirstSleepTcs = 3, kFirstWakeTcs = 5, kTcssPerSet = 2, kFastPathTcs = 7;
constexpr uint32_t kMsgLen = 8, kMsgResponse = 1u << 8, kMsgWrite = 1u << 16;   // rsc.c CMD_MSGID_*
constexpr uint32_t kStatusIssued = 1u << 8, kStatusComplete = 1u << 16;         // rsc.c CMD_STATUS_*
constexpr uint32_t kAmcEnable = 1u << 16, kAmcTrigger = 1u << 24;               // rsc.c TCS_AMC_MODE_*
constexpr uint64_t kTransferTimeoutNs = 200000000;

struct Request {
    uint8_t node;
    bool enabled;
    uint32_t tag, avg, peak;
};
struct Node {
    uint64_t sumAvg[kBuckets], maxPeak[kBuckets];
    bool perfMode[kBuckets];
};
struct Bcm {
    uint32_t addr, unit;
    uint16_t width;
    uint8_t vcd;
    bool keepaliveEarly;
    bool stale;                            // its last transfer failed
    uint64_t x[kBuckets], y[kBuckets];
};
struct Command {uint32_t addr, data; bool wait;};
struct Set {                               // the cached batches of one power state (rpmh.c batch_cache)
    Command commands[FUXI_ICC_BCMS];
    uint8_t batch[FUXI_ICC_BCMS + 1];      // commands per batch, ended by 0
};

IOLock *gIccLock;
bool gOn;                                  // set last, once everything below is ready
bool gInit = true;                         // voter.c init
bool gKeepEarly;                           // the keepalive_early managers, MM0, stay as the boot loader left them
volatile uint32_t *gRsc;
QcomRscLayout gLayout;
unsigned gCommandsPerTcs;
Node gNode[FUXI_ICC_NODES];
Bcm gBcm[FUXI_ICC_BCMS];
uint8_t gCommit[FUXI_ICC_BCMS], gWakeSleep[FUXI_ICC_BCMS];    // voter.c commit_list and ws_list, as indices into gBcm
unsigned gCommits, gWakeSleeps;
Set gWakeSet, gSleepSet;
bool gDirty;                               // the sleep and wake TCSs do not hold gSleepSet and gWakeSet
bool gCommitting, gStale;                  // inside commitBcms; a manager is marked stale
struct {uint32_t commits, batches, failures, timeouts, lastUs, maxUs, flushes;} gStats;
}

struct fuxi_icc_path {
    char client[16];
    uint16_t src, dst;
    uint8_t hops;                          // 0: free
    Request request[kMaxHops];
};

namespace {
fuxi_icc_path gPath[kMaxPaths];

uint64_t nowNs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

// ---- rpmh-rsc.c ----

uint32_t readTcs(uint32_t offset) {return gRsc[(kTcsBlock + offset) / 4];}
void writeTcs(uint32_t offset, uint32_t value) {
    gRsc[(kTcsBlock + offset) / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t tcsReg(unsigned tcs, uint32_t reg) {return gLayout.tcs_stride * tcs + reg;}
bool tcsIdle(unsigned tcs) {return readTcs(tcsReg(tcs, gLayout.status)) & 1;}

// __tcs_buffer_write. A command asks for a response when it carries the wait bit; rpmh_write_batch does not set wait_for_compl.
void writeCommands(unsigned tcs, unsigned first, const Command *commands, unsigned count) {
    uint32_t enable = readTcs(tcsReg(tcs, gLayout.cmd_enable));
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t at = tcsReg(tcs, gLayout.cmd_stride * (first + i));
        writeTcs(at + gLayout.cmd_msgid, kMsgLen | kMsgWrite | (commands[i].wait ? kMsgResponse : 0));
        writeTcs(at + gLayout.cmd_addr, commands[i].addr);
        writeTcs(at + gLayout.cmd_data, commands[i].data);
        enable |= 1u << (first + i);
    }
    writeTcs(tcsReg(tcs, gLayout.cmd_enable), enable);
}

// The interrupt status, or an idle controller with every command issued and every requested response back.
bool transferDone(const Command *commands, unsigned count) {
    if (readTcs(gLayout.irq_status) & 1u << kActiveTcs) return true;
    if (!tcsIdle(kActiveTcs)) return false;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t status = readTcs(tcsReg(kActiveTcs, gLayout.cmd_stride * i) + gLayout.cmd_data + 4);
        if (!(status & (commands[i].wait ? kStatusComplete : kStatusIssued | kStatusComplete))) return false;
    }
    return true;
}

template <typename Done> bool waitFor(Done done) {
    for (unsigned i = 0; i < 50; ++i) {
        if (done()) return true;
        IODelay(10);
    }
    for (const uint64_t end = nowNs() + kTransferTimeoutNs; nowNs() < end;) {
        if (done()) return true;
        IOSleep(1);
    }
    return done();
}

// rpmh_rsc_send_data and tcs_tx_done for one batch, with TCS 2 held by the caller.
int sendActive(const Command *commands, unsigned count) {
    if (!waitFor([] {return tcsIdle(kActiveTcs);})) {++gStats.timeouts; return -EBUSY;}
    const uint32_t control = tcsReg(kActiveTcs, gLayout.control), bit = 1u << kActiveTcs;
    writeTcs(0, readTcs(0) & ~bit);        // RSC_DRV_IRQ_ENABLE
    writeTcs(tcsReg(kActiveTcs, gLayout.cmd_enable), 0);
    writeTcs(gLayout.irq_clear, bit);
    // The stock driver leaves this register alone; the other drivers of TCS 2 set bits in it (QcomRpmh.c).
    writeTcs(tcsReg(kActiveTcs, gLayout.wait_for_cmpl), 0);
    writeCommands(kActiveTcs, 0, commands, count);
    // __tcs_set_trigger
    uint32_t value = readTcs(control) & ~kAmcTrigger;
    writeTcs(control, value);
    writeTcs(control, value & ~kAmcEnable);
    writeTcs(control, kAmcEnable);
    writeTcs(control, kAmcEnable | kAmcTrigger);
    IODelay(10);                           // the status registers still show the previous transfer right after the trigger
    const bool done = waitFor([&] {return transferDone(commands, count);});
    writeTcs(tcsReg(kActiveTcs, gLayout.cmd_enable), 0);
    writeTcs(gLayout.irq_clear, bit);
    writeTcs(control, 0);                  // as qcom_rpmh_finish leaves it for the other drivers of TCS 2
    if (done) return 0;
    ++gStats.timeouts;
    return -ETIMEDOUT;
}

// ---- rpmh.c ----

// rpmh_write_batch for RPMH_ACTIVE_ONLY_STATE.
int writeActive(const Set &set) {
    AppsSmmuLock tcsOwner;
    if (!tcsOwner.ready()) return -EBUSY;
    const Command *next = set.commands;
    for (const uint8_t *n = set.batch; *n; next += *n++) {
        ++gStats.batches;
        if (const int error = sendActive(next, *n)) return error;
    }
    return 0;
}

// find_slots and rpmh_rsc_write_ctrl_data: a batch stays inside one TCS.
int writeSet(const Set &set, unsigned firstTcs) {
    uint32_t used[kTcssPerSet] = {};
    const Command *next = set.commands;
    for (const uint8_t *n = set.batch; *n; next += *n++) {
        const uint32_t mask = (1u << *n) - 1;
        bool placed = false;
        for (unsigned t = 0; t < kTcssPerSet && !placed; ++t)
            for (unsigned slot = 0; slot + *n <= gCommandsPerTcs && !placed; ++slot) {
                if (used[t] & mask << slot) continue;
                used[t] |= mask << slot;
                writeCommands(firstTcs + t, slot, next, *n);
                placed = true;
            }
        if (!placed) return -ENOMEM;
    }
    return 0;
}

// ---- bcm-voter.c ----

uint64_t bcmDiv(uint64_t value, uint32_t base) {return value && value < base ? 1 : value / base;}

// bcm_aggregate
void aggregateBcm(unsigned b) {
    const fuxi_icc_bcm_desc &desc = fuxi_icc_bcms[b];
    Bcm &bcm = gBcm[b];
    for (unsigned k = 0; k < kBuckets; ++k) {
        uint64_t avg = 0, peak = 0;
        bool perfMode = false;
        for (unsigned i = 0; i < desc.num_nodes; ++i) {
            const unsigned n = fuxi_icc_bcm_nodes[desc.first_node + i];
            const uint64_t a = bcmDiv(gNode[n].sumAvg[k] * bcm.width, fuxi_icc_nodes[n].buswidth * fuxi_icc_nodes[n].channels);
            const uint64_t p = bcmDiv(gNode[n].maxPeak[k] * bcm.width, fuxi_icc_nodes[n].buswidth);
            if (a > avg) avg = a;
            if (p > peak) peak = p;
            perfMode |= gNode[n].perfMode[k];
        }
        bcm.x[k] = bcmDiv(avg * desc.vote_scale, bcm.unit);
        bcm.y[k] = bcmDiv(peak * desc.vote_scale, bcm.unit);
        if (desc.enable_mask && (bcm.x[k] || bcm.y[k])) {
            bcm.x[k] = 0;
            bcm.y[k] = desc.enable_mask | (perfMode ? desc.perf_mode_mask : 0);
        }
    }
    if (!desc.keepalive && !bcm.keepaliveEarly) return;
    if (gInit) {
        for (unsigned k = 0; k < kBuckets; ++k) bcm.x[k] = bcm.y[k] = kInitVote;
    } else if (!bcm.x[kAmc] && !bcm.y[kAmc]) {
        bcm.x[kAmc] = bcm.x[kWake] = bcm.y[kAmc] = bcm.y[kWake] = 1;
    }
}

// tcs_cmd_gen
Command bcmCommand(const Bcm &bcm, unsigned bucket, bool commit, bool wait) {
    const uint64_t x = bcm.x[bucket] > kVoteMask ? kVoteMask : bcm.x[bucket], y = bcm.y[bucket] > kVoteMask ? kVoteMask : bcm.y[bucket];
    return {bcm.addr, (commit ? 1u << 30 : 0) | (x || y ? 1u << 29 : 0) | (uint32_t)x << 14 | (uint32_t)y, wait};
}

// list_sort with cmp_vcd: stable, lowest virtual clock domain first.
void sortByVcd(uint8_t *list, unsigned count) {
    for (unsigned i = 1; i < count; ++i) {
        const uint8_t b = list[i];
        unsigned at = i;
        for (; at && gBcm[list[at - 1]].vcd > gBcm[b].vcd; --at) list[at] = list[at - 1];
        list[at] = b;
    }
}

// tcs_list_gen: the commit bit on the last manager of a virtual clock domain, batches that do not split a domain.
void buildSet(const uint8_t *list, unsigned count, unsigned bucket, Set &set) {
    memset(set.batch, 0, sizeof set.batch);
    unsigned batch = 0, domain = 0;
    for (unsigned i = 0; i < count; ++i) {
        ++domain;
        const bool commit = i + 1 == count || gBcm[list[i]].vcd != gBcm[list[i + 1]].vcd;
        if (commit) domain = 0;
        set.commands[i] = bcmCommand(gBcm[list[i]], bucket, commit, commit && (kTcsWait & 1u << bucket));
        if (++set.batch[batch] < kMaxPayload) continue;
        if (!commit) {
            set.batch[batch] = (uint8_t)(set.batch[batch] - domain);
            set.batch[batch + 1] = (uint8_t)domain;
        }
        ++batch;
    }
}

void addOnce(uint8_t *list, unsigned &count, unsigned b) {
    for (unsigned i = 0; i < count; ++i) if (list[i] == b) return;
    list[count++] = (uint8_t)b;
}
// qcom_icc_bcm_voter_add
void addBcm(unsigned b) {
    if (!gBcm[b].addr || (gKeepEarly && fuxi_icc_bcms[b].keepalive_early)) return;
    addOnce(gCommit, gCommits, b);
    addOnce(gWakeSleep, gWakeSleeps, b);
}

// qcom_icc_bcm_voter_commit. Managers whose transfer fails stay marked and go out again with fuxi_icc_retry.
int commitBcms() {
    if (!gCommits) return 0;
    for (unsigned i = 0; i < gCommits; ++i) aggregateBcm(gCommit[i]);
    sortByVcd(gCommit, gCommits);
    static Set active;
    __atomic_store_n(&gCommitting, true, __ATOMIC_SEQ_CST);
    buildSet(gCommit, gCommits, kAmc, active);
    // rpmh_invalidate
    gWakeSet.batch[0] = gSleepSet.batch[0] = 0;
    gDirty = true;
    const uint64_t start = nowNs();
    const int error = writeActive(active);
    ++gStats.commits;
    gStats.lastUs = (uint32_t)((nowNs() - start) / 1000);
    if (gStats.lastUs > gStats.maxUs) gStats.maxUs = gStats.lastUs;
    if (error) ++gStats.failures;
    for (unsigned i = 0; i < gCommits; ++i) gBcm[gCommit[i]].stale = error != 0;
    gCommits = 0;
    bool stale = false;
    for (const Bcm &bcm : gBcm) stale |= bcm.stale;
    __atomic_store_n(&gStale, stale, __ATOMIC_RELAXED);
    // The sleep and wake sets are kept whatever became of the active votes: they describe the requests, and a cluster power down
    // applies them.
    uint8_t list[FUXI_ICC_BCMS];
    unsigned count = 0, kept = 0;
    for (unsigned i = 0; i < gWakeSleeps; ++i) {
        const uint8_t b = gWakeSleep[i];
        if (gBcm[b].x[kWake] == gBcm[b].x[kSleep] && gBcm[b].y[kWake] == gBcm[b].y[kSleep]) continue;
        list[count++] = gWakeSleep[kept++] = b;
    }
    gWakeSleeps = kept;
    sortByVcd(list, count);
    buildSet(list, count, kWake, gWakeSet);
    buildSet(list, count, kSleep, gSleepSet);
    __atomic_store_n(&gCommitting, false, __ATOMIC_SEQ_CST);
    return error;
}

// ---- icc-rpmh.c and core.c ----

// aggregate_requests with qcom_icc_pre_aggregate and qcom_icc_aggregate
void aggregateNode(unsigned n) {
    Node &node = gNode[n];
    node = {};
    for (const fuxi_icc_path &path : gPath)
        for (unsigned h = 0; h < path.hops; ++h) {
            const Request &r = path.request[h];
            if (r.node != n) continue;
            const uint32_t tag = r.tag ? r.tag : (uint32_t)FUXI_ICC_TAG_ALWAYS, avg = r.enabled ? r.avg : 0, peak = r.enabled ? r.peak : 0;
            for (unsigned k = 0; k < kBuckets; ++k) {
                if (!(tag & 1u << k)) continue;
                node.sumAvg[k] += avg;
                if (peak > node.maxPeak[k]) node.maxPeak[k] = peak;
                if (tag & FUXI_ICC_TAG_PERF_MODE && (avg || peak)) node.perfMode[k] = true;
            }
        }
    for (unsigned b = 0; b < FUXI_ICC_BCMS; ++b)
        for (unsigned i = 0; i < fuxi_icc_bcms[b].num_nodes; ++i)
            if (fuxi_icc_bcm_nodes[fuxi_icc_bcms[b].first_node + i] == n) addBcm(b);
}

// apply_constraints with qcom_icc_set: one commit per pair of neighbours inside a provider. All managers belong to one voter, so
// the first pair sends everything and the others find nothing left.
int applyConstraints(const fuxi_icc_path &path) {
    int error = -EINVAL;
    for (unsigned h = 1; h < path.hops; ++h) {
        if (fuxi_icc_nodes[path.request[h].node].provider != fuxi_icc_nodes[path.request[h - 1].node].provider) continue;
        error = commitBcms();
        if (error) break;
    }
    return error;
}

// icc_set_bw
int setBandwidth(fuxi_icc_path &path, uint32_t avg, uint32_t peak) {
    const uint32_t oldAvg = path.request[0].avg, oldPeak = path.request[0].peak;
    if (path.src == FUXI_ICC_MASTER_CAMNOC_HF && (avg || peak)) gKeepEarly = false;
    auto store = [&](uint32_t a, uint32_t p) {
        for (unsigned h = 0; h < path.hops; ++h) {
            path.request[h].avg = a;
            path.request[h].peak = p;
            aggregateNode(path.request[h].node);
        }
    };
    store(avg, peak);
    const int error = applyConstraints(path);
    if (error) {
        store(oldAvg, oldPeak);
        applyConstraints(path);
    }
    return error;
}

int nodeIndex(uint16_t id) {
    for (unsigned n = 0; n < FUXI_ICC_NODES; ++n) if (fuxi_icc_nodes[n].id == id) return (int)n;
    return -1;
}

// path_find and path_init: breadth first, the first way found.
bool findPath(fuxi_icc_path &path, unsigned src, unsigned dst) {
    uint8_t queue[FUXI_ICC_NODES], from[FUXI_ICC_NODES], depth[FUXI_ICC_NODES] = {};
    unsigned head = 0, tail = 0;
    queue[tail++] = (uint8_t)src;
    depth[src] = 1;
    while (head < tail) {
        const unsigned n = queue[head++];
        if (n == dst) {
            if (depth[n] > kMaxHops) return false;
            path.hops = depth[n];
            for (unsigned h = path.hops, at = n; h--; at = from[at]) path.request[h] = {(uint8_t)at, true, 0, 0, 0};
            return true;
        }
        for (unsigned l = 0; l < fuxi_icc_nodes[n].num_links; ++l) {
            const int to = nodeIndex(fuxi_icc_links[fuxi_icc_nodes[n].first_link + l]);
            if (to < 0 || depth[to]) continue;
            depth[to] = depth[n] + 1;
            from[to] = (uint8_t)n;
            queue[tail++] = (uint8_t)to;
        }
    }
    return false;
}

// cmd_db_read_addr and cmd_db_read_aux_data; the header layout is in QcomRpmh.c, the auxiliary data struct bcm_db of icc-rpmh.h.
bool readBcmDb(const uint8_t *db, const char *name, Bcm &bcm) {
    auto u16 = [&](size_t at) {return (uint32_t)(db[at] | db[at + 1] << 8);};
    auto u32 = [&](size_t at) {return u16(at) | u16(at + 2) << 16;};
    if (u32(4) != QCOM_CMD_DB_MAGIC) return false;
    char id[8] = {};
    for (unsigned i = 0; i < sizeof id && name[i]; ++i) id[i] = name[i];
    for (size_t slave = 8; slave < 8 + 8 * 16 && u16(slave); slave += 16) {
        const size_t heads = 144 + u16(slave + 2), data = 144 + u16(slave + 4), count = u16(slave + 6);
        if (heads + count * 24 > kCmdDbSize) return false;
        for (size_t entry = heads; entry < heads + count * 24; entry += 24) {
            if (memcmp(db + entry, id, sizeof id)) continue;
            const size_t bytes = u16(entry + 20), at = data + u16(entry + 22);
            if (bytes < 8 || at + bytes > kCmdDbSize) return false;
            const uint32_t unit = u32(at);
            const uint16_t width = (uint16_t)u16(at + 4);
            bcm.unit = unit ? unit : 1;
            bcm.width = width ? width : 1;
            bcm.vcd = db[at + 6];
            bcm.addr = u32(entry + 16);
            return bcm.addr != 0;
        }
    }
    return false;
}

volatile uint32_t *mapRegion(uint64_t base, uint64_t size, IOMemoryMap *&map) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
}

// qcom_icc_rpmh_probe, qcom_icc_bcm_init. Runs once, with gIccLock held.
bool probe() {
    static bool tried;
    if (tried) return gOn;
    tried = true;
    unsigned enabled = 1;
    PE_parse_boot_argn("fuxi-icc", &enabled, sizeof enabled);
    gKeepEarly = enabled < 2;
    if (!enabled || !sm8550_apps_smmu_lock || !sm8550_apps_smmu_unlock) return false;
    IOMemoryMap *dbMap = nullptr, *rscMap = nullptr;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    volatile uint32_t *dbVa = mapRegion(kCmdDbBase, kCmdDbSize, dbMap);
    gRsc = mapRegion(kRscBase, kRscSize, rscMap);      // kept
    bool found = false;
    if (db && dbVa && gRsc) {
        for (uint32_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t word = dbVa[i / 4]; memcpy(db + i, &word, 4);}
        gLayout = qcom_rsc_layout(gRsc[0]);
        gCommandsPerTcs = gRsc[kPrntChldConfig / 4] >> 27 & 0x1f;      // rsc.c DRV_NCPT_SHIFT, DRV_NCPT_MASK
        for (unsigned b = 0; b < FUXI_ICC_BCMS; ++b) {
            gBcm[b].keepaliveEarly = fuxi_icc_bcms[b].keepalive_early;
            if (readBcmDb(db, fuxi_icc_bcms[b].name, gBcm[b])) found = true;
            else printf("[fuxi-icc] %s is not in the command DB\n", fuxi_icc_bcms[b].name);
        }
    }
    if (dbMap) dbMap->release();
    if (db) IOFreeData(db, kCmdDbSize);
    if (!found) {
        if (rscMap) rscMap->release();
        gRsc = nullptr;
        return false;
    }
    for (unsigned b = 0; b < FUXI_ICC_BCMS; ++b) {
        if (!fuxi_icc_bcms[b].keepalive && !gBcm[b].keepaliveEarly) continue;
        addBcm(b);
        commitBcms();
    }
    __atomic_store_n(&gOn, true, __ATOMIC_RELEASE);
    return true;
}

IOLock *lockIcc() {
    IOLock *lock = __atomic_load_n(&gIccLock, __ATOMIC_ACQUIRE);
    if (!lock) {
        IOLock *mine = IOLockAlloc();
        if (!mine) return nullptr;
        if (__atomic_compare_exchange_n(&gIccLock, &lock, mine, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) lock = mine;
        else IOLockFree(mine);
    }
    IOLockLock(lock);
    return lock;
}
struct IccGuard {
    IOLock *const lock = lockIcc();
    ~IccGuard() {if (lock) IOLockUnlock(lock);}
};

// The drivers that hold one vote for as long as they run. In the stock kernel each votes for itself and drops the vote when it
// suspends; the active-only tag has the same effect on the hardware, no vote in the sleep set.
struct FixedClient {
    char name[14];
    uint16_t src, dst;
    uint32_t avg, peak;
};
const FixedClient fixedClients[] FUXI_ICC_RO_CONST = {
    // The display: ib from kalama-sde.dtsi qcom,sde-ib-bw-vote <2500000 0 800000>, voted while the display is powered
    // (sde_power_handle.c sde_power_resource_enable). ab is one full screen layer as Linux dpu_plane.c _dpu_plane_calc_bw counts it:
    // 1080 pixels x 2684 lines (QcomSamsungE6Panel.h) x 120 Hz x 4 bytes. The stock ab comes from the closed composer.
    {"dpu-mnoc", FUXI_ICC_MASTER_MDP, FUXI_ICC_SLAVE_LLCC, 1391386, 2500000},
    {"dpu-ebi", FUXI_ICC_MASTER_LLCC, FUXI_ICC_SLAVE_EBI1, 1391386, 800000},
    {"dpu-reg", FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_DISPLAY_CFG, 0, 57000},       // qcom,sde-reg-bus VOTE_INDEX_LOW
    // UFS: kalama.dtsi ufshc_mem qcom,ufs-bus-bw,vectors-KBps, HS_RB_G5_L2.
    {"ufs-ddr", FUXI_ICC_MASTER_UFS_MEM, FUXI_ICC_SLAVE_EBI1, 5836800, 0},
    {"cpu-ufs", FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_UFS_MEM_CFG, 819200, 0},
    // The touch controller's SPI on QUP 1: spi-msm-geni.c spi_geni_probe with SPI_CORE2X_VOTE, APPS_PROC_TO_QUP_VOTE and
    // DEFAULT_SE_CLK x DEFAULT_BUS_WIDTH; geni_icc_set_bw votes each as average and as peak.
    {"spi4-core", FUXI_ICC_MASTER_QUP_CORE_1, FUXI_ICC_SLAVE_QUP_CORE_1, 100000, 100000},
    {"spi4-cfg", FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_QUP_1, 1190000, 1190000},
    {"spi4-mem", FUXI_ICC_MASTER_QUP_1, FUXI_ICC_SLAVE_EBI1, 76800, 76800},
    // The amplifier's I2C and the Bluetooth UART on QUP 2: GENI_DEFAULT_BW, 1 kB/s (i2c-msm-geni.c, msm_geni_serial.c).
    {"i2c8-core", FUXI_ICC_MASTER_QUP_CORE_2, FUXI_ICC_SLAVE_QUP_CORE_2, 1, 1},
    {"i2c8-cfg", FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_QUP_2, 1, 1},
    {"uart14-core", FUXI_ICC_MASTER_QUP_CORE_2, FUXI_ICC_SLAVE_QUP_CORE_2, 1, 1},
    {"uart14-cfg", FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_QUP_2, 1, 1},
    {"uart14-mem", FUXI_ICC_MASTER_QUP_2, FUXI_ICC_SLAVE_EBI1, 1, 1},
};

// icc_sync_state and qcom_icc_rpmh_sync_state: the boot votes of the keepalive managers give way to what the clients ask for.
void endBootPhase() {
    if (!gInit) return;
    gInit = false;
    for (unsigned b = 0; b < FUXI_ICC_BCMS; ++b) {
        if (!fuxi_icc_bcms[b].keepalive && !gBcm[b].keepaliveEarly) continue;
        gBcm[b].keepaliveEarly = false;
        addBcm(b);
        commitBcms();
    }
}
}

extern "C" struct fuxi_icc_path *fuxi_icc_get(const char *client, uint16_t src, uint16_t dst, uint32_t tag) {
    IccGuard guard;
    if (!guard.lock || !client || !probe()) return nullptr;
    const int from = nodeIndex(src), to = nodeIndex(dst);
    if (from < 0 || to < 0) return nullptr;
    for (fuxi_icc_path &path : gPath) {
        if (path.hops) continue;
        path = {};
        if (!findPath(path, (unsigned)from, (unsigned)to)) return nullptr;
        for (unsigned h = 0; h < path.hops; ++h) path.request[h].tag = tag;
        strlcpy(path.client, client, sizeof path.client);
        path.src = src;
        path.dst = dst;
        return &path;
    }
    printf("[fuxi-icc] no path left for %s\n", client);
    return nullptr;
}

extern "C" int fuxi_icc_set_bw(struct fuxi_icc_path *path, uint32_t avg_kbps, uint32_t peak_kbps) {
    if (!path) return 0;
    IccGuard guard;
    if (!guard.lock || !path->hops) return -EINVAL;
    return setBandwidth(*path, avg_kbps, peak_kbps);
}

extern "C" int fuxi_icc_enable(struct fuxi_icc_path *path, int enable) {
    if (!path) return 0;
    IccGuard guard;
    if (!guard.lock || !path->hops) return -EINVAL;
    for (unsigned h = 0; h < path->hops; ++h) path->request[h].enabled = enable != 0;
    return setBandwidth(*path, path->request[0].avg, path->request[0].peak);
}

extern "C" void fuxi_icc_put(struct fuxi_icc_path *path) {
    if (!path) return;
    IccGuard guard;
    if (!guard.lock || !path->hops) return;
    const fuxi_icc_path old = *path;
    path->hops = 0;
    for (unsigned h = 0; h < old.hops; ++h) aggregateNode(old.request[h].node);
    if (const int error = commitBcms()) printf("[fuxi-icc] release of %s: error %d\n", old.client, error);
}

extern "C" void fuxi_icc_start(void) {
    static bool started;
    if (__atomic_exchange_n(&started, true, __ATOMIC_ACQ_REL)) return;
    for (const FixedClient &c : fixedClients) {
        struct fuxi_icc_path *path = fuxi_icc_get(c.name, c.src, c.dst, FUXI_ICC_TAG_ACTIVE_ONLY);
        if (!path) return;
        if (const int error = fuxi_icc_set_bw(path, c.avg, c.peak)) printf("[fuxi-icc] %s: error %d\n", c.name, error);
    }
    IccGuard guard;
    if (guard.lock && gOn) endBootPhase();
}

extern "C" void fuxi_icc_retry(void) {
    if (!__atomic_load_n(&gStale, __ATOMIC_RELAXED)) return;
    IccGuard guard;
    if (!guard.lock) return;
    for (unsigned b = 0; b < FUXI_ICC_BCMS; ++b) if (gBcm[b].stale) addBcm(b);
    commitBcms();
}

// rpmh_rsc_pd_cb: rpmh_rsc_ctrlr_is_busy, then _rpmh_flush with rpmh_rsc_invalidate, the batches in the order they were cached. A
// thread stopped inside commitBcms counts as a running transfer (rpmh_flush: a taken cache_lock).
extern "C" int fuxi_icc_flush_sleep_sets(void) {
    if (!__atomic_load_n(&gOn, __ATOMIC_ACQUIRE)) return 0;
    if (__atomic_load_n(&gCommitting, __ATOMIC_SEQ_CST)) return -EBUSY;
    for (unsigned t = 0; t < kActiveTcss; ++t) if (!tcsIdle(t)) return -EBUSY;
    if (!tcsIdle(kFastPathTcs)) return -EBUSY;
    if (!gDirty) return 0;
    for (unsigned t = kFirstSleepTcs; t < kFirstSleepTcs + 2 * kTcssPerSet; ++t) writeTcs(tcsReg(t, gLayout.cmd_enable), 0);
    int error = writeSet(gWakeSet, kFirstWakeTcs);
    if (!error) error = writeSet(gSleepSet, kFirstSleepTcs);
    if (error) return error;
    gDirty = false;
    ++gStats.flushes;
    return 0;
}

extern "C" int fuxi_icc_bcm(const char *name, struct fuxi_icc_bcm_votes *out) {
    if (!name || !out || !__atomic_load_n(&gOn, __ATOMIC_ACQUIRE)) return -ENODEV;
    IccGuard guard;
    if (!guard.lock) return -ENOMEM;
    for (unsigned b = 0; b < FUXI_ICC_BCMS; ++b) {
        const Bcm &bcm = gBcm[b];
        if (strncmp(fuxi_icc_bcms[b].name, name, sizeof fuxi_icc_bcms[b].name) || !bcm.addr) continue;
        *out = {bcm.addr, bcm.unit, bcm.width, bcm.vcd, {}, {}};
        for (unsigned k = 0; k < kBuckets; ++k) {
            const uint32_t data = bcmCommand(bcm, k, false, false).data;
            out->x[k] = data >> 14 & kVoteMask;
            out->y[k] = data & kVoteMask;
        }
        return 0;
    }
    return -ENOENT;
}

extern "C" size_t fuxi_icc_text(char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    IccGuard guard;
    if (!guard.lock) return 0;
    static const char kHead[] FUXI_ICC_RO_CONST =
        "version=1 on=%u boot_phase=%u cmds_per_tcs=%u commits=%u batches=%u failures=%u timeouts=%u last_us=%u max_us=%u flushes=%u sleep_sets_written=%u\n";
    static const char kClient[] FUXI_ICC_RO_CONST = "client %s path=%u-%u tag=%u enabled=%u avg_kbps=%u peak_kbps=%u\n";
    static const char kBcm[] FUXI_ICC_RO_CONST = "bcm %s addr=%#x unit=%u width=%u vcd=%u active=%u,%u wake=%u,%u sleep=%u,%u stale=%u\n";
    size_t n = (size_t)snprintf(out, capacity, kHead, gOn, gInit, gCommandsPerTcs, gStats.commits, gStats.batches, gStats.failures,
                                gStats.timeouts, gStats.lastUs, gStats.maxUs, gStats.flushes, !gDirty);
    for (const fuxi_icc_path &path : gPath)
        if (path.hops && n < capacity)
            n += (size_t)snprintf(out + n, capacity - n, kClient, path.client, path.src, path.dst, path.request[0].tag,
                                  path.request[0].enabled, path.request[0].avg, path.request[0].peak);
    for (unsigned b = 0; b < FUXI_ICC_BCMS && n < capacity; ++b) {
        const Bcm &bcm = gBcm[b];
        uint32_t v[kBuckets];
        for (unsigned k = 0; k < kBuckets; ++k) v[k] = bcmCommand(bcm, k, false, false).data & 0x0fffffff;
        n += (size_t)snprintf(out + n, capacity - n, kBcm, fuxi_icc_bcms[b].name, bcm.addr, bcm.unit, bcm.width, bcm.vcd, v[kAmc] >> 14,
                              v[kAmc] & kVoteMask, v[kWake] >> 14, v[kWake] & kVoteMask, v[kSleep] >> 14, v[kSleep] & kVoteMask, bcm.stale);
    }
    return n < capacity ? n + 1 : capacity;
}
