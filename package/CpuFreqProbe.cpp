// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default-off CPU frequency control for the SM8550 EPSS frequency domains and the EPSS L3. `cpufreq=<n>`:
//   1  read-only: report each domain's enable bit, current/requested level and its highest LUT entry
//   2  additionally request that highest non-turbo level in domain 0 (the boot CPU's cluster)
//   3  the same in every domain once it reads enabled, and the highest L3 level
//   4  a governor for the domains (below), and the L3, LLCC and DDR votes of FuxiCpuDcvs.h for the CPUs' effective frequencies
// Optional `cpufreq-cap=<MHz>`: modes 3 and 4 stay at or below it (domains and L3).
// Register layout is the qcom-cpufreq-hw "epss" data of the pinned mainline tree (reg_enable 0x0, reg_domain_state 0x20,
// reg_dcvs_ctrl 0xb0, reg_freq_lut 0x100 with 4-byte rows, reg_perf_state 0x320, per-core perf_state rows +4*i for the
// policy's other CPUs when dcvs_ctrl bit 0 is set); the three domain windows come from the cpufreq@17d91000 node of
// sm8550.dtsi, their CPU counts from the cpus' qcom,freq-domain (3, 4, 1). The L3 is osm-l3.c "qcom,epss-l3" (the sm8550
// node interconnect@17d90000): REG_ENABLE 0x0, LUT 0x100 with 4-byte rows, vote EPSS_REG_L3_VOTE 0x90; only those three
// offsets are touched there. LUT row: bits 31:30 source, 18:16 core count (1 = turbo), 7:0 L value; an L value is a
// multiple of the 19.2 MHz bi_tcxo_div2 clock, source 0 is GPLL0/2.
// A cluster whose cores are all off reads enable 0 and state 0 (int-143 read at 7 s, before the secondary cores ran), so the
// probe maps the windows once and sheng_cpufreq_poll(), called every log round, votes each domain the first time it reads
// enabled and refreshes the row. Nothing here is validated on the device until a boot has shown it.
// Mode 4's governor samples every 8 ms while a touch, frames or a P domain at 35 % keep it active, every 16 ms otherwise, and more
// slowly with the panel off (CpuFreqSnapshot.h). A CPU's busy share is 1 - its idle time over the window (sheng_cpu_idle_mach, a
// kernel helper over recount). The frequency follows the stock "walt" governor with the stock settings: 1.25 x the CPU's demand,
// hispeed_freq from 90 % busy on, the stock minimums, the touch and power key boosts, and the limits by case, CPU and DDR
// temperature (FuxiCpuDcvs.h has the values and where they are from). GPU submits (NativeAdreno's submit count) at most 64 ms
// apart count as frames for 300 ms, in place of the stock related thread group. The XNU CPU numbers follow the DTS cpu order: cpus
// 0-2 are the A510 cores (domain 0, the E cluster), cpus 3-6 the A715/A710 cores (domain 1), cpu 7 the X3 (domain 2).
// `cpufreq-min=<MHz>` raises every domain's minimum, `cpufreq-boost=1` adds the one-core boost frequency, `cpufreq-skin=0` turns the
// case temperature limits off, `cpufreq-mem-bcm=0` the LLCC and DDR votes.
// Throttle count: in a window where a domain's busiest CPU was at least half busy, its domain state (the frequency the hardware
// runs, which also drops while the whole cluster idles) under 80 % of the vote counts as a throttled window, with the lowest seen.
// Ramp count: over the last 10 s, per domain, the windows whose busiest CPU was at least 90 % busy (such a cluster is rarely all
// idle at the read), how many of them still ran under a vote below the highest level (the window before the jump), and the running
// frequency in them as a percentage of the vote. The first two say what the governor's reaction costs, the third what the firmware
// limit costs. macOS runs 56 to 61, 10 s rows at 95 % busy or more: the mean vote was 98.8 to 100 % of the highest level in all 146,
// while the hardware ran d1 under 80 % of its vote in 15 to 36 % of those windows (as low as 1171 MHz of 2803), d2 in 2 to 13 %
// and d0 in none. The limit grows with the time all clusters stay loaded (run56 d1: 3 % of the windows at 50 s, 60 % at 200 s).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <string.h>
#include "CpuFreqSnapshot.h"
#include "FuxiCpuDcvs.h"
#define FUXI_ICC_API
#include "FuxiIcc.h"
#include "ShengPowerPolicy.h"
#include "ThermalPolicy.h"

extern "C" {
char native_cpufreq_row[120];
volatile uint32_t native_cpufreq_stage;
// Mode 4, per domain over the last 10 s: level changes, mean MHz, mean busy % of the busiest CPU
volatile uint32_t native_cpufreq_gov[9];
// Mode 4: touch boosts started since boot
volatile uint32_t native_cpufreq_boosts;
// Mode 4: frame periods started, governor windows spent in one
volatile uint32_t native_cpufreq_frame[2];
// Mode 4, per domain: busy windows (busiest CPU >= 50 %), throttled ones among them, lowest domain state (MHz) in a throttled one
volatile uint32_t native_cpufreq_throttle[9];
// Mode 4, per domain over the last 10 s: windows whose busiest CPU was at least 90 % busy, those of them voted below the highest level,
// the running frequency in them as a percentage of the vote
volatile uint32_t native_cpufreq_ramp[9];
// Mode 4, one record per governor window (8 ms while active, 16 ms idle) while the diagnostic export holds a ring (BootDiagExport.c kernel.cpufreq.bin): the window's end
// (mach units), per domain the voted and the running frequency (MHz, the domain state register) and the busiest CPU's busy share (per
// mille), and flags (1 touch, 2 frames). native_cpufreq_count counts every record; the ring keeps the last CpuFreqRing.
struct native_cpufreq_rec {uint64_t abs; uint16_t vote_mhz[3], state_mhz[3], busy_pm[3]; uint16_t flags; uint32_t reserved;};
struct native_cpufreq_rec *native_cpufreq_ring;
volatile uint32_t native_cpufreq_count;
volatile uint32_t sheng_bright_save = 0u;
extern volatile uint32_t native_adreno_method_stats[22][4] __attribute__((weak_import));
uint32_t native_adreno_submit_count(void) __attribute__((weak_import));
extern volatile uint32_t native_hid_input_events[8] __attribute__((weak_import));
extern volatile int32_t native_keyboard_hid_stats[6] __attribute__((weak_import));
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern volatile uint32_t native_external_display_active __attribute__((weak_import));
extern volatile uint32_t sheng_thermal_pressure_level __attribute__((weak_import));
extern volatile uint32_t sheng_sched_low_power __attribute__((weak_import));
extern void sheng_wifi_awdl_panel_power(int on) __attribute__((weak_import));
bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *out) __attribute__((weak_import));
extern volatile uint32_t armcpu_cpu_init_completed __attribute__((weak_import));
void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores) __attribute__((weak_import));
uint64_t sheng_cpu_idle_mach(int cpu);
}
static_assert(sizeof(native_cpufreq_rec) == 32, "cpufreq record");
enum {kCpuFreqRing = 32768};   // BootDiagExport.c CpuFreqRing

// GPU submits at most this far apart count as frames, and frames hold for this long.
static constexpr unsigned kFrameHoldMs = 300;
static constexpr uint64_t kFrameGapNs = 64000000ull;

namespace {
#ifdef __APPLE__
#define CF_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define CF_RO_CONST
#endif
static const uint64_t kDomainBase[3] CF_RO_CONST = {0x17d91000, 0x17d92000, 0x17d93000};
static const unsigned kDomainCpus[3] CF_RO_CONST = {3, 4, 1};
constexpr uint64_t kL3Base = 0x17d90000;
constexpr uint64_t kWindowSize = 0x1000;
constexpr uint32_t kRegEnable = 0x0, kRegDomainState = 0x20, kRegDcvsCtrl = 0xb0, kRegFreqLut = 0x100, kRegPerfState = 0x320;
constexpr uint32_t kRegL3Vote = 0x90;
constexpr unsigned kLutEntries = 40;
constexpr uint32_t kXoKHz = 19200;        // bi_tcxo_div2
constexpr uint32_t kGpllHalfKHz = 300000; // GPLL0 600 MHz / CLK_HW_DIV 2
static const unsigned kDomainFirstCpu[3] CF_RO_CONST = {0, 3, 7};

struct Window {
    IOMemoryMap *map;
    uintptr_t va;
    int voted;          // level written, -1 none
    uint32_t votedKHz;
    uint32_t preKHz;    // domain state the first time it read enabled, before the vote
};
Window gDomain[3], gL3;
unsigned gMode;
uint32_t gCapKHz;
IOLock *gLock;
IOLock *gMemBcmLock;

struct L3Levels {
    unsigned count;
    uint8_t index[kLutEntries];
    uint32_t khz[kLutEntries];
};
L3Levels gL3Levels;

uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}
uint32_t lutKHz(uint32_t row) {return (row >> 30) ? kXoKHz * (row & 0xff) : kGpllHalfKHz;}

// Highest non-turbo LUT level (at or below the cap when one is set); the table ends at two equal frequencies.
int pickLevel(uintptr_t va, bool turboMatters, uint32_t *khzOut, unsigned *rowsOut) {
    int best = -1; uint32_t bestKHz = 0, prev = 0; unsigned rows = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        uint32_t row = rd32(va, kRegFreqLut + i * 4);
        uint32_t khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        rows = i + 1;
        prev = khz;
        if (turboMatters && ((row >> 16) & 7) == 1) continue;
        if (gCapKHz && khz > gCapKHz) continue;
        if (khz >= bestKHz) {best = (int)i; bestKHz = khz;}
    }
    if (khzOut) *khzOut = bestKHz;
    if (rowsOut) *rowsOut = rows;
    return best;
}

bool mapWindow(Window &w, uint64_t base) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, kWindowSize);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? static_cast<uintptr_t>(w.map->getVirtualAddress()) : 0;
    w.voted = -1;
    return w.va != 0;
}

void voteDomain(unsigned d) {
    Window &w = gDomain[d];
    uint32_t khz = 0;
    int level = pickLevel(w.va, true, &khz, nullptr);
    if (level < 0) return;
    w.preKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
    wr32(w.va, kRegPerfState, (uint32_t)level);
    if (rd32(w.va, kRegDcvsCtrl) & 1)
        for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, (uint32_t)level);
    w.voted = level;
    w.votedKHz = khz;
}

void voteL3() {
    uint32_t khz = 0;
    int level = pickLevel(gL3.va, false, &khz, nullptr);
    if (level < 0) return;
    wr32(gL3.va, kRegL3Vote, (uint32_t)level);
    gL3.voted = level;
    gL3.votedKHz = khz;
}

void buildL3Levels() {
    gL3Levels.count = 0;
    if (!gL3.va) return;
    uint32_t prev = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t row = rd32(gL3.va, kRegFreqLut + i * 4), khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        prev = khz;
        if (gCapKHz && khz > gCapKHz) continue;
        unsigned at = gL3Levels.count;
        while (at > 0 && gL3Levels.khz[at - 1] > khz) {
            gL3Levels.khz[at] = gL3Levels.khz[at - 1];
            gL3Levels.index[at] = gL3Levels.index[at - 1];
            --at;
        }
        gL3Levels.khz[at] = khz;
        gL3Levels.index[at] = (uint8_t)i;
        ++gL3Levels.count;
    }
}

void setL3Level(unsigned at) {
    if (!gL3.va || at >= gL3Levels.count) return;
    const uint32_t level = gL3Levels.index[at];
    wr32(gL3.va, kRegL3Vote, level);
    gL3.voted = (int)level;
    gL3.votedKHz = gL3Levels.khz[at];
}

void lockMemBcm() { if (gMemBcmLock) IOLockLock(gMemBcmLock); }
void unlockMemBcm() { if (gMemBcmLock) IOLockUnlock(gMemBcmLock); }

uint32_t readPowerMode() {
    return sheng_power_read_mode();
}
volatile bool gDisplayPowered = true;
volatile uint32_t gGovWakeSeq = 0;
volatile uint32_t gGovWantInputWake = 0;
uint32_t readPanelOff() {
    const uint32_t internalOff =
        ((&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0) ||
         !__atomic_load_n(&gDisplayPowered, __ATOMIC_ACQUIRE)) ? 1u : 0u;
    const uint32_t extActive =
        (&native_external_display_active && __atomic_load_n(&native_external_display_active, __ATOMIC_ACQUIRE) != 0) ? 1u : 0u;
    return (internalOff && !extActive) ? 1u : 0u;
}
uint32_t readThermalLevel() {
    return &sheng_thermal_pressure_level ? __atomic_load_n(&sheng_thermal_pressure_level, __ATOMIC_ACQUIRE) : 0u;
}

void refreshRow() {
    static const char kFmtHead[] CF_RO_CONST = "CPUFREQ";
    static const char kFmtNomap[] CF_RO_CONST = " d%u:nomap";
    static const char kFmtVoted[] CF_RO_CONST = " d%u:e%u c%u v%d@%u pre%u";
    static const char kFmtPerf[] CF_RO_CONST = " d%u:e%u c%u p%u";
    static const char kFmtL3Nomap[] CF_RO_CONST = " L3:nomap";
    static const char kFmtL3Voted[] CF_RO_CONST = " L3:e%u v%d@%u";
    static const char kFmtL3Idle[] CF_RO_CONST = " L3:e%u";
    char *out = native_cpufreq_row;
    const size_t cap = sizeof(native_cpufreq_row);
    unsigned n = (unsigned)snprintf(out, cap, kFmtHead);
    for (unsigned d = 0; d < 3 && n < cap; ++d) {
        Window &w = gDomain[d];
        if (!w.va) {n += (unsigned)snprintf(out + n, cap - n, kFmtNomap, d); continue;}
        uint32_t enable = rd32(w.va, kRegEnable) & 1, state = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz / 1000;
        if (w.voted >= 0)
            n += (unsigned)snprintf(out + n, cap - n, kFmtVoted, d, enable, state, w.voted, w.votedKHz / 1000,
                                    w.preKHz / 1000);
        else
            n += (unsigned)snprintf(out + n, cap - n, kFmtPerf, d, enable, state, rd32(w.va, kRegPerfState));
    }
    if (n < cap) {
        if (!gL3.va) snprintf(out + n, cap - n, kFmtL3Nomap);
        else if (gL3.voted >= 0) snprintf(out + n, cap - n, kFmtL3Voted, rd32(gL3.va, kRegEnable) & 1, gL3.voted, gL3.votedKHz / 1000);
        else snprintf(out + n, cap - n, kFmtL3Idle, rd32(gL3.va, kRegEnable) & 1);
    }
}

// Mode 4: the governor (see the header).
static const int kCpuDomain[] CF_RO_CONST = {0, 0, 0, 1, 1, 1, 1, 2};
constexpr unsigned kCpus = sizeof kCpuDomain / sizeof kCpuDomain[0];
constexpr uint32_t kAllCpus = (1u << kCpus) - 1u;
struct Levels {
    unsigned count;
    uint8_t index[kLutEntries];   // LUT rows in ascending frequency within the floor and the cap, the boost row last
    uint32_t khz[kLutEntries];
    bool hasBoost;
    uint8_t boostIndex;
    uint32_t boostKHz;
};
Levels gLevels[3];
uint32_t gFloorKHz;
uint32_t gLastAwdlPanelOff = 0u;
bool gBoostEnabled;
bool gMemBcmEnabled = true;
bool gSkinLimit = true;
uint32_t gAppliedRecMask = kAllCpus;
volatile uint32_t gWakeBoostSeq = 0;   // display-on events
constexpr int32_t kThermalNone = THERMAL_NONE;

// The LLCC and DDR clients of the memory latency tables (kalama.dtsi llcc_dcvs_sp and ddr_dcvs_sp: MASTER_APPSS_PROC to SLAVE_LLCC
// and MASTER_LLCC to SLAVE_EBI1). dcvs_icc.c commit_icc_freq votes the frequency times qcom,bus-width as peak bandwidth.
constexpr uint32_t kDdrBytes = 4, kLlccBytes = 16;
struct MemVote {
    struct fuxi_icc_path *ddr, *llcc;
    uint32_t ddrKHz, llccKHz, sends, fails;
};
MemVote gMemVote;

// Published independently of the diagnostic ring. Only the sampler touches EPSS; readers copy under gLock.
struct DomainSnapshot {
    uint32_t mapped, enabled, ready, stateKHz, voteKHz, voteValid;
    uint32_t lutMinKHz, lutMaxKHz, minKHz, maxKHz, busyPm;
    uint32_t boostKHz, boostActive;
};
struct L3Snapshot {
    uint32_t mapped, enabled, voteValid, voteKHz, lutMinKHz, lutMaxKHz;
};
struct MemBcmSnapshot {
    uint32_t enabled, ready, ddrKHz, llccKHz, sends, fails;
    struct fuxi_icc_bcm_votes mc0, sh0, acv;   // of all clients together
};
struct CpuSnapshot {
    uint64_t sequence, sampleNs, intervalNs;
    uint32_t mode, busyValid, flags, cpuBusyPm[kCpus];
    uint32_t powerMode, panelOff, thermalLevel, skinKHz[3], ddrHotSteps, heatPaused;
    int32_t skinMc;
    DomainSnapshot domain[3];
    L3Snapshot l3;
    MemBcmSnapshot memBcm;
};
struct LutBounds {uint32_t minKHz, maxKHz; bool read;};
LutBounds gLutBounds[3], gL3LutBounds;
sheng_cpufreq_lut_snapshot gRawLutSnapshot;
static_assert(sizeof(sheng_cpufreq_lut_domain) == 200 && sizeof(sheng_cpufreq_lut_snapshot) == 616, "CPU LUT snapshot ABI v2");
CpuSnapshot gSnapshot;
uint64_t gSnapshotSequence;
IOLock *gSnapshotLock; // Release-published after the probe has initialized gLock and the first sample.

void snapshotBegin(uint64_t t, uint64_t intervalNs, const uint32_t *cpuBusy, uint32_t flags) {
    gSnapshot = {};
    gSnapshot.sequence = ++gSnapshotSequence;
    absolutetime_to_nanoseconds(t, &gSnapshot.sampleNs);
    gSnapshot.intervalNs = intervalNs;
    gSnapshot.mode = gMode;
    gSnapshot.busyValid = cpuBusy != nullptr;
    gSnapshot.flags = flags;
    gSnapshot.powerMode = readPowerMode();
    gSnapshot.panelOff = readPanelOff();
    gSnapshot.thermalLevel = readThermalLevel();
    if (cpuBusy) for (unsigned c = 0; c < kCpus; ++c) gSnapshot.cpuBusyPm[c] = cpuBusy[c];
}

void captureRawLut(unsigned d) {
    sheng_cpufreq_lut_domain &raw = gRawLutSnapshot.domain[d];
    if (raw.flags & SHENG_CPUFREQ_LUT_FLAG_CAPTURED) return;
    raw.first_cpu = kDomainFirstCpu[d];
    raw.cpu_count = kDomainCpus[d];
    raw.register_base = kDomainBase[d];
    raw.sample_ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &raw.sample_ns);
    raw.flags = SHENG_CPUFREQ_LUT_FLAG_CAPTURED | SHENG_CPUFREQ_LUT_FLAG_ENABLED;
    raw.duplicate_frequency_index = SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX;
    uint32_t previousKHz = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t row = rd32(gDomain[d].va, kRegFreqLut + i * 4);
        const uint32_t khz = lutKHz(row);
        raw.row[i] = row;
        raw.row_count = i + 1;
        if (i && khz == previousKHz &&
            raw.duplicate_frequency_index == SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX) {
            // Preserve the complete raw table. This is only a candidate end
            // marker for comparison with the reference parser.
            raw.duplicate_frequency_index = i;
            raw.flags |= SHENG_CPUFREQ_LUT_FLAG_DUPLICATE_FREQUENCY;
        }
        previousKHz = khz;
    }
    raw.row_count = kLutEntries;
}

void snapshotDomain(unsigned d, bool enabled, bool ready, uint32_t busyPm) {
    Window &w = gDomain[d];
    DomainSnapshot &s = gSnapshot.domain[d];
    s.mapped = w.va != 0;
    s.enabled = enabled;
    s.ready = enabled && ready;
    LutBounds &bounds = gLutBounds[d];
    if (enabled) captureRawLut(d);
    if (enabled && !bounds.read) {
        const sheng_cpufreq_lut_domain &raw = gRawLutSnapshot.domain[d];
        const unsigned rows = raw.duplicate_frequency_index == SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX
            ? raw.row_count : raw.duplicate_frequency_index;
        for (unsigned i = 0; i < rows; ++i) {
            const uint32_t row = raw.row[i], khz = lutKHz(row);
            if (((row >> 16) & 7) == 1) continue;
            if (!bounds.minKHz || khz < bounds.minKHz) bounds.minKHz = khz;
            if (khz > bounds.maxKHz) bounds.maxKHz = khz;
        }
        bounds.read = true;
    }
    s.lutMinKHz = bounds.minKHz; s.lutMaxKHz = bounds.maxKHz;
    if (gLevels[d].count) {
        s.minKHz = gLevels[d].khz[0]; s.maxKHz = gLevels[d].khz[gLevels[d].count - 1];
    }
    s.boostKHz = gLevels[d].hasBoost ? gLevels[d].boostKHz : 0;
    s.boostActive = enabled && gLevels[d].hasBoost && w.voted >= 0 && w.voted == gLevels[d].boostIndex;
    s.busyPm = busyPm;
    if (!enabled) return;
    s.stateKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
    s.voteValid = w.voted >= 0;
    if (s.voteValid) s.voteKHz = w.votedKHz;
}

void snapshotL3() {
    L3Snapshot &s = gSnapshot.l3;
    s.mapped = gL3.va != 0;
    if (!gL3.va) return;
    const bool enabled = (rd32(gL3.va, kRegEnable) & 1) != 0;
    s.enabled = enabled;
    if (enabled && !gL3LutBounds.read) {
        uint32_t prev = 0;
        for (unsigned i = 0; i < kLutEntries; ++i) {
            const uint32_t row = rd32(gL3.va, kRegFreqLut + i * 4), khz = lutKHz(row);
            if (i > 0 && khz == prev) break;
            prev = khz;
            if (!gL3LutBounds.minKHz || khz < gL3LutBounds.minKHz) gL3LutBounds.minKHz = khz;
            if (khz > gL3LutBounds.maxKHz) gL3LutBounds.maxKHz = khz;
        }
        gL3LutBounds.read = true;
    }
    s.lutMinKHz = gL3LutBounds.minKHz;
    s.lutMaxKHz = gL3LutBounds.maxKHz;
    if (enabled) {
        s.voteValid = gL3.voted >= 0;
        if (s.voteValid) s.voteKHz = gL3.votedKHz;
    }
}

void snapshotMemBcm() {
    MemBcmSnapshot &s = gSnapshot.memBcm;
    s.enabled = gMemBcmEnabled ? 1u : 0u;
    s.ready = gMemVote.ddr && gMemVote.llcc;
    s.ddrKHz = gMemVote.ddrKHz;
    s.llccKHz = gMemVote.llccKHz;
    s.sends = gMemVote.sends;
    s.fails = gMemVote.fails;
    (void)fuxi_icc_bcm("MC0", &s.mc0);
    (void)fuxi_icc_bcm("SH0", &s.sh0);
    (void)fuxi_icc_bcm("ACV", &s.acv);
}

void initMemVote() {
    if (!gMemBcmEnabled || gMemVote.ddr) return;
    gMemVote.ddr = fuxi_icc_get("memlat-ddr", FUXI_ICC_MASTER_LLCC, FUXI_ICC_SLAVE_EBI1, FUXI_ICC_TAG_ACTIVE_ONLY);
    gMemVote.llcc = fuxi_icc_get("memlat-llcc", FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_LLCC, FUXI_ICC_TAG_ACTIVE_ONLY);
}

// The CPUs' request for the DDR and LLCC frequency; 0 drops it.
bool applyMemVote(uint32_t ddrKHz, uint32_t llccKHz) {
    bool ok = true;
    if (ddrKHz != gMemVote.ddrKHz) {
        if (!fuxi_icc_set_bw(gMemVote.ddr, 0, ddrKHz * kDdrBytes)) gMemVote.ddrKHz = ddrKHz; else ok = false;
    }
    if (llccKHz != gMemVote.llccKHz) {
        if (!fuxi_icc_set_bw(gMemVote.llcc, 0, llccKHz * kLlccBytes)) gMemVote.llccKHz = llccKHz; else ok = false;
    }
    ++(ok ? gMemVote.sends : gMemVote.fails);
    return ok;
}

// The lowest level at or above a frequency (cpufreq RELATION_L), the highest when all are below; and the highest at or below one.
unsigned levelFor(const Levels &l, uint32_t khz) {
    unsigned at = 0;
    while (at + 1 < l.count && l.khz[at] < khz) ++at;
    return at;
}
unsigned levelUnder(const Levels &l, uint32_t khz) {
    unsigned at = l.count - 1;
    while (at > 0 && l.khz[at] > khz) --at;
    return at;
}

void buildLevels(unsigned d) {
    Levels &l = gLevels[d];
    l.count = 0;
    l.hasBoost = false;
    l.boostIndex = 0;
    l.boostKHz = 0;
    uint32_t prev = 0;
    unsigned rows = 0;
    uint32_t lastRow = 0, lastKHz = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t row = rd32(gDomain[d].va, kRegFreqLut + i * 4), khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        prev = khz;
        rows = i + 1;
        lastRow = row;
        lastKHz = khz;
        if (((row >> 16) & 7) == 1 || (gCapKHz && khz > gCapKHz)) continue;
        unsigned at = l.count;
        while (at > 0 && l.khz[at - 1] > khz) {l.khz[at] = l.khz[at - 1]; l.index[at] = l.index[at - 1]; --at;}
        l.khz[at] = khz; l.index[at] = (uint8_t)i; ++l.count;
    }
    // Drop the levels under the floor, keeping at least the highest.
    unsigned first = 0;
    while (first + 1 < l.count && l.khz[first] < gFloorKHz) ++first;
    for (unsigned i = first; i < l.count; ++i) {l.khz[i - first] = l.khz[i]; l.index[i - first] = l.index[i];}
    l.count -= first;
    // The last row, for one core alone, is the boost frequency; the stock driver enables it (qcom-cpufreq-hw.c boost_enabled).
    if (gBoostEnabled && rows > 0 && l.count > 0 && ((lastRow >> 16) & 7) == 1 &&
        (!gCapKHz || lastKHz <= gCapKHz) && lastKHz > l.khz[l.count - 1]) {
        l.hasBoost = true;
        l.boostIndex = (uint8_t)(rows - 1);
        l.boostKHz = lastKHz;
        l.khz[l.count] = lastKHz;
        l.index[l.count] = l.boostIndex;
        ++l.count;
    }
}

void setLevel(unsigned d, unsigned at) {
    Window &w = gDomain[d];
    const uint32_t level = gLevels[d].index[at];
    wr32(w.va, kRegPerfState, level);
    if (rd32(w.va, kRegDcvsCtrl) & 1)
        for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, level);
    w.voted = (int)level;
    w.votedKHz = gLevels[d].khz[at];
}

unsigned findLevelAtForVoted(const Levels &l, int voted) {
    if (voted < 0 || !l.count) return 0;
    for (unsigned i = 0; i < l.count; ++i)
        if ((int)l.index[i] == voted) return i;
    return 0;
}

sheng_cpufreq_policy currentPolicy() {
    return sheng_cpufreq_compute_policy(readPowerMode(), readPanelOff());
}

// The domain's minimum: the stock scaling_min_freq, and the 120 Hz silver minimum with the panel on.
uint32_t minKHz(unsigned d, bool panelOff) {
    const uint32_t khz = d == 0 && !panelOff ? (uint32_t)FUXI_WALT_SILVER_120HZ_KHZ : fuxi_walt_min_khz[d];
    return khz > gFloorKHz ? khz : gFloorKHz;
}

void quiesceForSleep() {
    if (gMode < 2 || !gLock) return;
    IOLockLock(gLock);
    for (unsigned d = 0; d < 3; ++d) {
        Window &w = gDomain[d];
        if (!w.va || !(rd32(w.va, kRegEnable) & 1)) continue;
        Levels &l = gLevels[d];
        if (!l.count) buildLevels(d);
        if (!l.count) continue;
        const unsigned minAt = levelFor(l, minKHz(d, true));
        if (w.voted != (int)l.index[minAt]) setLevel(d, minAt);
        snapshotDomain(d, true, true, 0);
    }
    if (gL3.va && gMode >= 3 && (rd32(gL3.va, kRegEnable) & 1)) {
        if (!gL3Levels.count) buildL3Levels();
        if (gL3Levels.count) {
            if (gL3.voted != (int)gL3Levels.index[0]) setL3Level(0);
        } else if (gL3.voted != 0) {
            wr32(gL3.va, kRegL3Vote, 0u);
            gL3.voted = 0;
            gL3.votedKHz = lutKHz(rd32(gL3.va, kRegFreqLut));
        }
        snapshotL3();
    }
    IOLockUnlock(gLock);
    if (gMemVote.ddr) {
        lockMemBcm();
        if (gMemVote.ddrKHz || gMemVote.llccKHz) (void)applyMemVote(0, 0);
        unlockMemBcm();
        IOLockLock(gLock);
        snapshotMemBcm();
        IOLockUnlock(gLock);
    }
    const bool armInitDone = (&armcpu_cpu_init_completed != nullptr &&
        __atomic_load_n(&armcpu_cpu_init_completed, __ATOMIC_ACQUIRE) != 0);
    if (__atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE) != kAllCpus &&
        &sched_perfcontrol_update_recommended_cores && armInitDone) {
        sched_perfcontrol_update_recommended_cores(kAllCpus);
        __atomic_store_n(&gAppliedRecMask, kAllCpus, __ATOMIC_RELEASE);
    }
}

void governorThread(void *, wait_result_t) {
    uint64_t lastIdle[kCpus] = {}, lastT = mach_absolute_time();
    for (unsigned c = 0; c < kCpus; ++c) lastIdle[c] = sheng_cpu_idle_mach((int)c);
    unsigned cur[3] = {};
    bool ready[3] = {}, l3Ready = false;
    fuxi_walt_cpu walt[kCpus] = {};
    uint64_t touchAbs = 0, touchEnd = 0, wakeAbs = 0, wakeEnd = 0, frameAbs = 0, frameEnd = 0;
    nanoseconds_to_absolutetime((uint64_t)FUXI_TOUCH_BOOST_MS * 1000000, &touchAbs);
    nanoseconds_to_absolutetime((uint64_t)FUXI_WAKE_BOOST_MS * 1000000, &wakeAbs);
    nanoseconds_to_absolutetime((uint64_t)kFrameHoldMs * 1000000, &frameAbs);
    // Touch reports (native_hid_input_events[6]), hardware and home button events ([4], [5]; [3] is a 1 s periodic tick) and the
    // keyboard cover's reports (native_keyboard_hid_stats[1]).
    auto hidActivity = [&]() -> uint32_t {
        uint32_t count = 0;
        if (&native_hid_input_events) count += native_hid_input_events[6] + native_hid_input_events[4] + native_hid_input_events[5];
        if (&native_keyboard_hid_stats) count += static_cast<uint32_t>(native_keyboard_hid_stats[1]);
        return count;
    };
    uint32_t hidCount = hidActivity();
    // Track all GPU submit methods (Method 5/19/21 via exported helper when linked, else [5]+[19]+[21]).
    auto gpuSubmitCount = [&]() -> uint32_t {
        if (&native_adreno_submit_count) return native_adreno_submit_count();
        if (!&native_adreno_method_stats) return 0;
        return native_adreno_method_stats[5][0] + native_adreno_method_stats[19][0] + native_adreno_method_stats[21][0];
    };
    uint32_t submits = gpuSubmitCount();
    uint64_t lastSubmitNs = 0;
    bool haveSubmit = false;
    uint64_t winNs = 0, khzNs[3] = {}, busyNs[3] = {};
    uint32_t changes[3] = {};
    uint32_t full[3] = {}, late[3] = {};
    uint64_t fullVote[3] = {}, fullState[3] = {};   // sums of MHz over the windows counted in full
    bool active = false, wasSleeping = false;
    uint64_t memDownNs = 0;
    ShengThermalBoostSnapshot tsnap = {};
    bool haveTsnap = false;
    fuxi_skin_state skinSt = {};
    fuxi_ddr_hot_state ddrHotSt = {};
    uint32_t heatPaused = 0, curRecMask = kAllCpus;
    uint32_t wakeSeq = __atomic_load_n(&gWakeBoostSeq, __ATOMIC_ACQUIRE);
    for (;;) {
        if (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE)) {
            if (!wasSleeping) {
                quiesceForSleep();
                curRecMask = __atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE);
                wasSleeping = true;
            }
            IOSleep(50);
            continue;
        }
        if (wasSleeping) {
            wasSleeping = false;
            IOLockLock(gLock);
            for (unsigned d = 0; d < 3; ++d)
                if (ready[d]) cur[d] = findLevelAtForVoted(gLevels[d], gDomain[d].voted);
            IOLockUnlock(gLock);
            memDownNs = 0;
            curRecMask = __atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE);
            haveSubmit = false;
            submits = gpuSubmitCount();
            for (unsigned c = 0; c < kCpus; ++c) walt[c] = {};
            lastT = mach_absolute_time();
            for (unsigned c = 0; c < kCpus; ++c) lastIdle[c] = sheng_cpu_idle_mach((int)c);
        }
        const sheng_cpufreq_policy prePolicy = currentPolicy();
        const uint32_t sleepMs = active ? prePolicy.poll_active_ms : prePolicy.poll_idle_ms;
        if (!readPanelOff() && !active) {
            const uint32_t seenWake = __atomic_load_n(&gGovWakeSeq, __ATOMIC_ACQUIRE);
            __atomic_store_n(&gGovWantInputWake, 1u, __ATOMIC_SEQ_CST);
            if (hidActivity() != hidCount) {
                __atomic_store_n(&gGovWantInputWake, 0u, __ATOMIC_RELEASE);
            } else {
                assert_wait_timeout((event_t)&gGovWakeSeq, THREAD_UNINT, sleepMs, kMillisecondScale);
                if (__atomic_load_n(&gGovWakeSeq, __ATOMIC_ACQUIRE) != seenWake || hidActivity() != hidCount) {
                    clear_wait(current_thread(), THREAD_AWAKENED);
                } else {
                    thread_block(THREAD_CONTINUE_NULL);
                }
                __atomic_store_n(&gGovWantInputWake, 0u, __ATOMIC_RELEASE);
            }
        } else {
            IOSleep(sleepMs);
        }
        const uint64_t t = mach_absolute_time(), dt = t - lastT;
        lastT = t;
        if (!dt) continue;
        uint64_t nowNs = 0, ns = 0;
        absolutetime_to_nanoseconds(t, &nowNs);
        absolutetime_to_nanoseconds(dt, &ns);
        winNs += ns;
        const uint32_t powerMode = readPowerMode();
        const bool panelOff = readPanelOff() != 0;
        const sheng_cpufreq_policy policy = currentPolicy();
        if (&sheng_sched_low_power)
            __atomic_store_n(&sheng_sched_low_power, policy.sched_low_power ? 1u : 0u, __ATOMIC_RELEASE);
        const uint32_t nowHid = hidActivity();
        if (nowHid != hidCount) {
            hidCount = nowHid;
            if (!panelOff) {
                if (t >= touchEnd) native_cpufreq_boosts = native_cpufreq_boosts + 1;
                touchEnd = t + touchAbs;
            }
        }
        const uint32_t nowWake = __atomic_load_n(&gWakeBoostSeq, __ATOMIC_ACQUIRE);
        if (nowWake != wakeSeq) {
            wakeSeq = nowWake;
            wakeEnd = t + wakeAbs;
        }
        if (&native_adreno_submit_count || &native_adreno_method_stats) {
            const uint32_t now = gpuSubmitCount();
            if (now != submits) {
                submits = now;
                if (!panelOff && haveSubmit && nowNs >= lastSubmitNs && nowNs - lastSubmitNs <= kFrameGapNs) {
                    if (t >= frameEnd) native_cpufreq_frame[0] = native_cpufreq_frame[0] + 1;
                    frameEnd = t + frameAbs;
                }
                lastSubmitNs = nowNs;
                haveSubmit = true;
            }
        }
        const bool framing = !panelOff && t < frameEnd, touching = !panelOff && t < touchEnd, waking = !panelOff && t < wakeEnd;
        if (framing) native_cpufreq_frame[1] = native_cpufreq_frame[1] + 1;
        uint64_t busy[3] = {};   // per mille of the busiest CPU
        uint32_t cpuBusy[kCpus] = {};
        for (unsigned c = 0; c < kCpus; ++c) {
            const uint64_t idle = sheng_cpu_idle_mach((int)c), di = idle - lastIdle[c];
            lastIdle[c] = idle;
            cpuBusy[c] = di >= dt ? 0u : (uint32_t)((dt - di) * 1000 / dt);
            const int d = kCpuDomain[c];
            if (cpuBusy[c] > busy[d]) busy[d] = cpuBusy[c];
        }
        native_cpufreq_rec rec = {};
        rec.abs = t;
        rec.flags = (touching ? 1 : 0) | (framing ? 2 : 0);
        IOLockLock(gLock);
        // What the window's load asks of its domain and of the memory: the busy share at the frequency the domain was voted.
        uint32_t domainKHz[3] = {};
        fuxi_mem_request memWant = {};
        for (unsigned c = 0; c < kCpus; ++c) {
            const unsigned d = (unsigned)kCpuDomain[c];
            const uint32_t ranKHz = ready[d] ? gLevels[d].khz[cur[d]] : 0u;
            const uint32_t next = fuxi_walt_next_khz(d, fuxi_walt_demand(&walt[c], cpuBusy[c], ranKHz), cpuBusy[c], framing ? 1 : 0);
            if (next > domainKHz[d]) domainKHz[d] = next;
            fuxi_memlat_add(&memWant, d, (uint32_t)((uint64_t)ranKHz * cpuBusy[c] / 1000u));
        }
        if (touching && memWant.l3_khz < FUXI_TOUCH_L3_KHZ) memWant.l3_khz = FUXI_TOUCH_L3_KHZ;
        snapshotBegin(t, ns, cpuBusy, rec.flags);
        ShengThermalBoostSnapshot latest = {};
        if (&sheng_thermal_boost_snapshot && sheng_thermal_boost_snapshot(&latest)) {
            uint64_t afterNs = 0;
            absolutetime_to_nanoseconds(mach_absolute_time(), &afterNs);
            if (sheng_thermal_snapshot_fresh(latest.sample_count, latest.sample_ns, afterNs, 2000000000ull)) {
                tsnap = latest;
                haveTsnap = true;
                heatPaused = fuxi_cpu_pause_update(heatPaused, tsnap.core_mc);
                fuxi_ddr_hot_update(&ddrHotSt, tsnap.sample_count, tsnap.mem_mc, kLutEntries);
            }
        }
        const int32_t skinMc = gSkinLimit && haveTsnap ? tsnap.skin_mc : kThermalNone;
        uint32_t skinKHz[3] = {};
        fuxi_skin_update(&skinSt, skinMc, powerMode == SHENG_PM_HIGH_POWER, skinKHz);
        if (touching && powerMode != SHENG_PM_LOW_POWER) fuxi_scroll_raise(skinMc, skinKHz);
        const uint32_t heatMask = kAllCpus & ~(heatPaused | (skinSt.ccc ? (uint32_t)FUXI_SKIN_CCC_CPUS : 0u) |
            (haveTsnap && tsnap.xo_tier ? (uint32_t)FUXI_XO_PAUSE_CPUS : 0u));
        for (unsigned d = 0; d < 3; ++d) {
            Window &w = gDomain[d];
            if (!w.va || !(rd32(w.va, kRegEnable) & 1)) {
                snapshotDomain(d, false, false, (uint32_t)busy[d]);
                continue;
            }
            Levels &l = gLevels[d];
            if (!ready[d]) {
                buildLevels(d);
                if (!l.count) {snapshotDomain(d, true, false, (uint32_t)busy[d]); continue;}
                w.preKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
                cur[d] = l.count - 1;
                setLevel(d, cur[d]);
                ready[d] = true;
            }
            const uint32_t curKHz = l.khz[cur[d]];
            const uint32_t stateKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
            if (busy[d] >= 500) {
                volatile uint32_t *th = &native_cpufreq_throttle[d * 3];
                th[0] = th[0] + 1;
                if (stateKHz && stateKHz * 5 < curKHz * 4) {
                    th[1] = th[1] + 1;
                    if (!th[2] || stateKHz / 1000 < th[2]) th[2] = stateKHz / 1000;
                }
                if (busy[d] >= 900 && stateKHz) {
                    ++full[d];
                    if (cur[d] + 1 < l.count) ++late[d];
                    fullVote[d] += curKHz / 1000;
                    fullState[d] += stateKHz / 1000;
                }
            }
            // The limits: low power mode, the case temperature, the DDR temperature.
            unsigned maxAt = l.count - 1;
            if (policy.max_khz[d]) maxAt = levelUnder(l, policy.max_khz[d]);
            if (skinKHz[d]) {const unsigned at = levelUnder(l, skinKHz[d]); if (at < maxAt) maxAt = at;}
            if (d > 0 && ddrHotSt.steps) {
                const unsigned at = l.count - 1 > ddrHotSt.steps ? l.count - 1 - ddrHotSt.steps : 0u;
                if (at < maxAt) maxAt = at;
            }
            uint32_t lowKHz = minKHz(d, panelOff);
            if (touching && lowKHz < fuxi_touch_khz[d]) lowKHz = fuxi_touch_khz[d];
            if (waking && lowKHz < fuxi_wake_khz[d]) lowKHz = fuxi_wake_khz[d];
            unsigned want = levelFor(l, domainKHz[d] > lowKHz ? domainKHz[d] : lowKHz);
            if (want > maxAt) want = maxAt;
            if (want != cur[d]) {cur[d] = want; setLevel(d, want); ++changes[d];}
            khzNs[d] += (uint64_t)l.khz[cur[d]] / 1000 * ns;
            busyNs[d] += busy[d] * ns / 10;
            snapshotDomain(d, true, ready[d], (uint32_t)busy[d]);
            rec.vote_mhz[d] = (uint16_t)(l.khz[cur[d]] / 1000);
            rec.state_mhz[d] = (uint16_t)(gSnapshot.domain[d].stateKHz / 1000);
            rec.busy_pm[d] = (uint16_t)busy[d];
        }
        if (gL3.va && gMode >= 3 && (rd32(gL3.va, kRegEnable) & 1)) {
            if (!l3Ready) {
                buildL3Levels();
                l3Ready = gL3Levels.count != 0;
                if (!l3Ready && gL3.voted < 0) voteL3();
            }
            if (l3Ready) {
                unsigned wantL3 = 0;
                while (wantL3 + 1 < gL3Levels.count && gL3Levels.khz[wantL3] < memWant.l3_khz) ++wantL3;
                if (gL3.voted != (int)gL3Levels.index[wantL3]) setL3Level(wantL3);
            }
        }
        snapshotL3();
        snapshotMemBcm();
        gSnapshot.skinMc = skinMc;
        for (unsigned d = 0; d < 3; ++d) gSnapshot.skinKHz[d] = skinKHz[d];
        gSnapshot.ddrHotSteps = ddrHotSt.steps;
        gSnapshot.heatPaused = kAllCpus & ~heatMask;
        IOLockUnlock(gLock);
        if (panelOff != gLastAwdlPanelOff) {
            gLastAwdlPanelOff = panelOff;
            if (&sheng_wifi_awdl_panel_power) sheng_wifi_awdl_panel_power(panelOff ? 0 : 1);
        }
        const bool schedReady = ready[0] && ready[1] && ready[2] && &sched_perfcontrol_update_recommended_cores &&
            &armcpu_cpu_init_completed && __atomic_load_n(&armcpu_cpu_init_completed, __ATOMIC_ACQUIRE) != 0;
        if (schedReady && heatMask != curRecMask) {
            sched_perfcontrol_update_recommended_cores(heatMask);
            curRecMask = heatMask;
            __atomic_store_n(&gAppliedRecMask, curRecMask, __ATOMIC_RELEASE);
        }
        active = framing || touching || waking || (!panelOff && (busy[1] >= 350 || busy[2] >= 350));
        fuxi_icc_retry();
        if (gMemVote.ddr) {
            lockMemBcm();
            // With the panel off the lowest rows are dropped to no vote, as the stock kernel's sleep set does (dcvs_fp.c).
            uint32_t ddr = panelOff && memWant.ddr_khz <= FUXI_DDR_MIN_KHZ ? 0u : memWant.ddr_khz;
            const uint32_t llcc = panelOff && memWant.llcc_khz <= FUXI_LLCC_MIN_KHZ ? 0u : memWant.llcc_khz;
            if (ddrHotSt.hot && ddr < FUXI_DDR_HOT_KHZ) ddr = FUXI_DDR_HOT_KHZ;
            const uint32_t ddrUp = ddr > gMemVote.ddrKHz ? ddr : gMemVote.ddrKHz;
            const uint32_t llccUp = llcc > gMemVote.llccKHz ? llcc : gMemVote.llccKHz;
            const bool lower = ddr < gMemVote.ddrKHz || llcc < gMemVote.llccKHz;
            memDownNs = lower ? memDownNs + ns : 0;
            if (lower && memDownNs >= FUXI_MEM_DOWN_HOLD_NS) {
                if (applyMemVote(ddr, llcc)) memDownNs = 0;
            } else if (ddrUp != gMemVote.ddrKHz || llccUp != gMemVote.llccKHz) {
                (void)applyMemVote(ddrUp, llccUp);
            }
            unlockMemBcm();
        }
        if (native_cpufreq_rec *ring = native_cpufreq_ring) {
            const uint32_t n = __atomic_fetch_add(&native_cpufreq_count, 1u, __ATOMIC_RELAXED);
            ring[n & (kCpuFreqRing - 1)] = rec;
        }
        if (winNs >= 10000000000ull) {
            for (unsigned d = 0; d < 3; ++d) {
                native_cpufreq_gov[d * 3] = changes[d];
                native_cpufreq_gov[d * 3 + 1] = (uint32_t)(khzNs[d] / winNs);
                native_cpufreq_gov[d * 3 + 2] = (uint32_t)(busyNs[d] / winNs);
                changes[d] = 0; khzNs[d] = busyNs[d] = 0;
                native_cpufreq_ramp[d * 3] = full[d];
                native_cpufreq_ramp[d * 3 + 1] = late[d];
                native_cpufreq_ramp[d * 3 + 2] = fullVote[d] ? (uint32_t)(fullState[d] * 100 / fullVote[d]) : 0;
                full[d] = late[d] = 0; fullVote[d] = fullState[d] = 0;
            }
            winNs = 0;
        }
    }
}
}

extern "C" size_t sheng_cpufreq_snapshot_text(char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    CpuSnapshot s = {};
    if (IOLock *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        s = gSnapshot;
        IOLockUnlock(lock);
    }
    uint64_t nowNs = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &nowNs);
    const uint64_t ageNs = s.sequence && nowNs >= s.sampleNs ? nowNs - s.sampleNs : 0;
    const uint32_t recMask = __atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE);
    static const char kFmtVer[] CF_RO_CONST =
        "version=1 available=%u sequence=%llu sample_ns=%llu age_ns=%llu interval_ns=%llu mode=%u busy_valid=%u touch_boost=%u frame_floor=%u boost_enabled=%u power_mode=%u panel_off=%u thermal_level=%u rec_mask=0x%x skin_mc=%d skin_max_khz=%u,%u,%u ddr_hot_steps=%u paused=0x%x\n";
    static const char kFmtDom[] CF_RO_CONST =
        "d%u cpus=%s cores=%s mapped=%u enabled=%u ready=%u state_khz=%u vote_khz=%u vote_valid=%u busy_pm=%u lut_min_khz=%u lut_max_khz=%u min_khz=%u max_khz=%u boost_khz=%u boost_active=%u\n";
    static const char kFmtL3[] CF_RO_CONST =
        "l3 mapped=%u enabled=%u vote_khz=%u vote_valid=%u lut_min_khz=%u lut_max_khz=%u\n";
    static const char kFmtMem[] CF_RO_CONST =
        "mem_bcm enabled=%u ready=%u ddr_khz=%u llcc_khz=%u mc0_vote=%u sh0_vote=%u acv_vote=%u mc0_unit=%u mc0_width=%u sh0_unit=%u sh0_width=%u sends=%u fails=%u\n";
    static const char kFmtBusy[] CF_RO_CONST =
        "cpu_busy_pm=%u,%u,%u,%u,%u,%u,%u,%u\n";
    static const char kCpus0[] CF_RO_CONST = "0-2", kCpus1[] CF_RO_CONST = "3-6", kCpus2[] CF_RO_CONST = "7";
    static const char kCore0[] CF_RO_CONST = "A510/E", kCore1[] CF_RO_CONST = "A715+A710/M", kCore2[] CF_RO_CONST = "X3/P";
    size_t n = (size_t)snprintf(out, capacity, kFmtVer,
        s.sequence != 0, (unsigned long long)s.sequence, (unsigned long long)s.sampleNs,
        (unsigned long long)ageNs, (unsigned long long)s.intervalNs, s.mode, s.busyValid, s.flags & 1, (s.flags >> 1) & 1, gBoostEnabled ? 1u : 0u,
        s.powerMode, s.panelOff, s.thermalLevel, recMask, (int)s.skinMc, s.skinKHz[0], s.skinKHz[1], s.skinKHz[2], s.ddrHotSteps, s.heatPaused);
    const char *const cpus[] = {kCpus0, kCpus1, kCpus2}, *const cores[] = {kCore0, kCore1, kCore2};
    for (unsigned d = 0; d < 3 && n < capacity; ++d) {
        const DomainSnapshot &v = s.domain[d];
        n += (size_t)snprintf(out + n, capacity - n, kFmtDom,
            d, cpus[d], cores[d], v.mapped, v.enabled, v.ready, v.stateKHz, v.voteKHz, v.voteValid, v.busyPm,
            v.lutMinKHz, v.lutMaxKHz, v.minKHz, v.maxKHz, v.boostKHz, v.boostActive);
    }
    if (n < capacity) n += (size_t)snprintf(out + n, capacity - n, kFmtL3,
        s.l3.mapped, s.l3.enabled, s.l3.voteKHz, s.l3.voteValid, s.l3.lutMinKHz, s.l3.lutMaxKHz);
    if (n < capacity) n += (size_t)snprintf(out + n, capacity - n, kFmtMem,
        s.memBcm.enabled, s.memBcm.ready, s.memBcm.ddrKHz, s.memBcm.llccKHz, s.memBcm.mc0.y[0], s.memBcm.sh0.y[0], s.memBcm.acv.y[0],
        s.memBcm.mc0.unit, s.memBcm.mc0.width, s.memBcm.sh0.unit, s.memBcm.sh0.width, s.memBcm.sends, s.memBcm.fails);
    if (n < capacity) n += (size_t)snprintf(out + n, capacity - n, kFmtBusy,
        s.cpuBusyPm[0], s.cpuBusyPm[1], s.cpuBusyPm[2], s.cpuBusyPm[3],
        s.cpuBusyPm[4], s.cpuBusyPm[5], s.cpuBusyPm[6], s.cpuBusyPm[7]);
    return n < capacity ? n + 1 : capacity; // Include the NUL for CTLTYPE_STRING and size-only sysctl queries.
}

extern "C" size_t fuxi_cpufreq_snap_line(char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    CpuSnapshot s = {};
    if (IOLock *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        s = gSnapshot;
        IOLockUnlock(lock);
    }
    if (!s.sequence) return 0;
    const uint32_t recMask = __atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE);
    static const char kFmt[] CF_RO_CONST =
        "d0=%u/%uM(%u%%) d1=%u/%uM(%u%%) d2=%u/%uM(%u%%) l3=%uM llcc=%uM ddr=%uM(mc0=%u) fl=%u rec=%#x | skin=%d max=%u/%u/%uM ddrhot=%u paused=%#x";
    const int n = snprintf(out, capacity, kFmt,
        s.domain[0].stateKHz / 1000u, s.domain[0].voteKHz / 1000u, s.domain[0].busyPm / 10u,
        s.domain[1].stateKHz / 1000u, s.domain[1].voteKHz / 1000u, s.domain[1].busyPm / 10u,
        s.domain[2].stateKHz / 1000u, s.domain[2].voteKHz / 1000u, s.domain[2].busyPm / 10u,
        s.l3.voteKHz / 1000u,
        s.memBcm.llccKHz / 1000u, s.memBcm.ddrKHz / 1000u, s.memBcm.mc0.y[0],
        s.flags, recMask, (int)s.skinMc, s.skinKHz[0] / 1000u, s.skinKHz[1] / 1000u, s.skinKHz[2] / 1000u,
        s.ddrHotSteps, s.heatPaused);
    return n > 0 ? (size_t)n : 0;
}

extern "C" size_t sheng_cpufreq_lut_snapshot_copy(void *out, size_t capacity) {
    if (!out || capacity < sizeof(sheng_cpufreq_lut_snapshot)) return 0;
    sheng_cpufreq_lut_snapshot snapshot = {};
    snapshot.version = SHENG_CPUFREQ_LUT_VERSION;
    snapshot.byte_size = sizeof(snapshot);
    snapshot.domain_count = SHENG_CPUFREQ_LUT_DOMAINS;
    snapshot.entries_per_domain = SHENG_CPUFREQ_LUT_ENTRIES;
    for (unsigned d = 0; d < SHENG_CPUFREQ_LUT_DOMAINS; ++d)
        snapshot.domain[d].duplicate_frequency_index = SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX;
    if (IOLock *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        for (unsigned d = 0; d < SHENG_CPUFREQ_LUT_DOMAINS; ++d)
            snapshot.domain[d] = gRawLutSnapshot.domain[d];
        IOLockUnlock(lock);
    }
    memcpy(out, &snapshot, sizeof(snapshot));
    return sizeof(snapshot);
}

extern "C" void sheng_cpufreq_poll(void) {
    if (!gMode || !gLock) return;
    IOLockLock(gLock);
    for (unsigned d = 0; d < 3; ++d) {
        Window &w = gDomain[d];
        bool wanted = gMode == 3 || (gMode == 2 && d == 0);
        if (w.va && wanted && w.voted < 0 && (rd32(w.va, kRegEnable) & 1)) voteDomain(d);
    }
    if (gL3.va && gMode >= 3 && gL3.voted < 0 && (rd32(gL3.va, kRegEnable) & 1)) voteL3();
    refreshRow();
    if (gMode < 4 || !gSnapshot.sequence) {
        snapshotBegin(mach_absolute_time(), 0, nullptr, 0);
        for (unsigned d = 0; d < 3; ++d)
            snapshotDomain(d, gDomain[d].va && (rd32(gDomain[d].va, kRegEnable) & 1), false, 0);
        snapshotL3();
        snapshotMemBcm();
    }
    native_cpufreq_stage = 2;
    IOLockUnlock(gLock);
}

extern "C" void fuxi_cpufreq_display_power(bool on) {
    __atomic_store_n(&gDisplayPowered, on, __ATOMIC_RELEASE);
    if (on) {
        __atomic_fetch_add(&gWakeBoostSeq, 1u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gGovWakeSeq, 1u, __ATOMIC_RELEASE);
        thread_wakeup((event_t)&gGovWakeSeq);
    }
}

extern "C" void fuxi_cpufreq_wake(void) {
    if (!__atomic_load_n(&gGovWantInputWake, __ATOMIC_ACQUIRE)) return;
    if (__atomic_exchange_n(&gGovWantInputWake, 0u, __ATOMIC_ACQ_REL)) {
        __atomic_fetch_add(&gGovWakeSeq, 1u, __ATOMIC_RELEASE);
        thread_wakeup((event_t)&gGovWakeSeq);
    }
}

extern "C" void sheng_cpufreq_sleep_quiesce(void) {
    quiesceForSleep();
}

extern "C" int sheng_cpufreq_bright_save_control(int set, int value) {
    if (gMode < 4) return -1;
    if (!set) return (int)__atomic_load_n(&sheng_bright_save, __ATOMIC_ACQUIRE);
    if (value < 0 || value > 1) return -2;
    __atomic_store_n(&sheng_bright_save, (uint32_t)value, __ATOMIC_RELEASE);
    return 0;
}

extern "C" void sheng_cpufreq_probe(void) {
    unsigned mode = 0, capMHz = 0, minMHz = 0, boostEn = 0, memBcmEn = 1, skinLimit = 1, brightSave = 1;
    PE_parse_boot_argn("cpufreq", &mode, sizeof(mode));
    PE_parse_boot_argn("cpufreq-cap", &capMHz, sizeof(capMHz));
    PE_parse_boot_argn("cpufreq-min", &minMHz, sizeof(minMHz));
    PE_parse_boot_argn("cpufreq-boost", &boostEn, sizeof(boostEn));
    PE_parse_boot_argn("cpufreq-mem-bcm", &memBcmEn, sizeof(memBcmEn));
    static const char kArgSkin[] CF_RO_CONST = "cpufreq-skin";
    PE_parse_boot_argn(kArgSkin, &skinLimit, sizeof(skinLimit));
    // Read by the GPU governor (GpuPowerProbe.cpp).
    static const char kArgBrightSave[] CF_RO_CONST = "cpufreq-bright-save";
    PE_parse_boot_argn(kArgBrightSave, &brightSave, sizeof(brightSave));
    __atomic_store_n(&sheng_bright_save, brightSave != 0 ? 1u : 0u, __ATOMIC_RELEASE);
    gLastAwdlPanelOff = 0u;
    gFloorKHz = minMHz * 1000;
    gBoostEnabled = (boostEn != 0);
    gMemBcmEnabled = (memBcmEn != 0);
    gSkinLimit = (skinLimit != 0);
    if (gLock) return;
    fuxi_icc_start();
    if (!mode) return;
    gLock = IOLockAlloc();
    if (!gLock) return;
    gMemBcmLock = IOLockAlloc();
    __atomic_store_n(&gAppliedRecMask, kAllCpus, __ATOMIC_RELEASE);
    for (unsigned d = 0; d < SHENG_CPUFREQ_LUT_DOMAINS; ++d)
        gRawLutSnapshot.domain[d].duplicate_frequency_index = SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX;
    native_cpufreq_stage = 1;
    gCapKHz = capMHz * 1000;
    for (unsigned d = 0; d < 3; ++d) mapWindow(gDomain[d], kDomainBase[d]);
    mapWindow(gL3, kL3Base);
    if (mode >= 4) initMemVote();
    gMode = mode;
    sheng_cpufreq_poll();
    __atomic_store_n(&gSnapshotLock, gLock, __ATOMIC_RELEASE);
    if (mode >= 4) {
        thread_t thread = nullptr;
        if (kernel_thread_start(governorThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    }
}
