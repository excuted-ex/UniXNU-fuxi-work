// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only SM8550 TSENS + EPSS LMh sampler for Xiaomi 13 (fuxi), aligned with UniXNU-sheng.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include "ThermalProbe.h"
#include "ThermalPolicy.h"

extern "C" {
volatile uint32_t native_thermal_info[9];
volatile int32_t native_thermal_mc[THERMAL_CONTROLLERS][THERMAL_SENSORS];
volatile uint32_t native_thermal_over[THERMAL_CONTROLLERS];
volatile int32_t native_thermal_now[THERMAL_GROUPS], native_thermal_peak[THERMAL_GROUPS];
volatile uint32_t native_thermal_lmh[3][8];
volatile int32_t native_thermal_limit[3][8];
// Latest pmk8550_xo_therm (0x044) reading in millidegrees C (updated by ShengBattery ADC5 Gen3).
volatile int32_t native_fuxi_xo_mc = THERMAL_NONE;
// Latest case temperature in millidegrees C (ShengBattery, FuxiCpuDcvs.h fuxi_skin_mc).
volatile int32_t native_fuxi_skin_mc = THERMAL_NONE;
// Stateful pmk8550_xo_therm hysteresis tier (0=nominal, 1=78 C/8 C hyst, 2=80 C/10 C hyst) folded into ThermalLevel.
volatile uint32_t native_fuxi_xo_tier = 0;

uint64_t sheng_cpu_idle_mach(int cpu) __attribute__((weak_import));
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern volatile uint32_t native_external_display_active __attribute__((weak_import));
extern volatile uint32_t sheng_thermal_pressure_level __attribute__((weak_import));
void sheng_thermal_level_tick(void) __attribute__((weak_import));
void sheng_thermal_probe(void);
void sheng_thermal_sample(void);
unsigned sheng_thermal_row(unsigned index, char *row, unsigned size);
bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *out);
}

namespace {
static const uint64_t kDomainBase[3] SHENG_THERMAL_RO_CONST = {0x17d91000, 0x17d92000, 0x17d93000};
static const unsigned kDomainFirstCpu[3] SHENG_THERMAL_RO_CONST = {0, 3, 7};
static const unsigned kDomainCpus[3] SHENG_THERMAL_RO_CONST = {3, 4, 1};
constexpr unsigned kCpus = 8;
constexpr uint32_t kRegEnable = 0x0, kRegDomainState = 0x20, kRegDcvsCtrl = 0xb0, kRegFreqLut = 0x100, kRegPerfState = 0x320;
static const uint32_t kRegNearIntrClr[3] SHENG_THERMAL_RO_CONST = {0x300, 0x304, 0x30c};
constexpr unsigned kLutEntries = 40;
constexpr uint32_t kXoKHz = 19200;
constexpr uint64_t kGicd = 0x17100000;
constexpr uint32_t kGicdIspendr1 = 0x204;
static const unsigned kLimitSpi[3] SHENG_THERMAL_RO_CONST = {30, 31, 19};

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
Window gTm[THERMAL_CONTROLLERS], gSrot[THERMAL_CONTROLLERS], gDomain[3], gGicd;
uint32_t gCtrl[THERMAL_CONTROLLERS];
bool gReady;
volatile uint8_t gBusy;
unsigned gPeriodMs;
uint64_t gLastAbs, gLastIdle[kCpus];
thermal_limit gLimit[3];

bool mapWindow(Window &w, uint64_t base) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, THERMAL_WINDOW);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
uint32_t rd(const Window &w, uint32_t reg) {return w.va[reg / 4];}

void sampleTemperatures() {
    int32_t mc[THERMAL_CONTROLLERS][THERMAL_SENSORS];
    for (unsigned c = 0; c < THERMAL_CONTROLLERS; ++c) {
        uint32_t upper = 0, critical = 0;
        for (unsigned s = 0; s < THERMAL_SENSORS; ++s) {
            mc[c][s] = THERMAL_NONE;
            if (!thermal_sensor_enabled(gCtrl[c], s)) continue;
            uint32_t status[THERMAL_READ_TRIES];
            unsigned reads = 0;
            do status[reads] = rd(gTm[c], THERMAL_TM_STATUS + 4 * s);
            while (!(status[reads++] & THERMAL_STATUS_VALID) && reads < THERMAL_READ_TRIES);
            int32_t value = THERMAL_NONE;
            if (thermal_pick(status, reads, &value)) mc[c][s] = value;
            native_thermal_mc[c][s] = mc[c][s];
            const uint32_t flags = (status[reads - 1] >> THERMAL_STATUS_FLAGS_SHIFT) & THERMAL_STATUS_FLAGS_MASK;
            if (flags & 4) upper |= 1u << s;
            if (flags & 0x18) critical |= 1u << s;
        }
        native_thermal_over[c] = upper | critical << 16;
    }
    int32_t now[THERMAL_GROUPS];
    thermal_groups(mc, now);
    for (unsigned g = 0; g < THERMAL_GROUPS; ++g) {
        native_thermal_now[g] = now[g];
        if (now[g] != THERMAL_NONE && (native_thermal_peak[g] == THERMAL_NONE || now[g] > native_thermal_peak[g]))
            native_thermal_peak[g] = now[g];
    }
}

bool busyShares(unsigned busy[3]) {
    if (!sheng_cpu_idle_mach) return false;
    const uint64_t t = mach_absolute_time(), dt = t - gLastAbs;
    const bool measured = gLastAbs != 0 && dt != 0;
    gLastAbs = t;
    for (unsigned d = 0; d < 3; ++d) {
        busy[d] = 0;
        for (unsigned c = kDomainFirstCpu[d]; c < kDomainFirstCpu[d] + kDomainCpus[d]; ++c) {
            const uint64_t idle = sheng_cpu_idle_mach((int)c), spent = idle - gLastIdle[c];
            gLastIdle[c] = idle;
            if (!measured) continue;
            const unsigned share = spent >= dt ? 0 : (unsigned)(1000 - spent * 1000 / dt);
            if (share > busy[d]) busy[d] = share;
        }
    }
    return measured;
}

void sampleDomains() {
    unsigned busy[3] = {0, 0, 0};
    const bool measured = busyShares(busy);
    const uint32_t pending = gGicd.va ? rd(gGicd, kGicdIspendr1) : 0;
    for (unsigned d = 0; d < 3; ++d) {
        const Window &w = gDomain[d];
        if (!w.va) continue;
        const uint32_t enable = rd(w, kRegEnable) & 1, ctrl = rd(w, kRegDcvsCtrl);
        const uint32_t running = (rd(w, kRegDomainState) & 0xff) * kXoKHz;
        uint32_t voted = 0;
        const unsigned rows = (ctrl & 1) ? kDomainCpus[d] : 1;
        for (unsigned i = 0; i < rows; ++i) {
            const uint32_t level = rd(w, kRegPerfState + 4 * i);
            if (level >= kLutEntries) continue;
            const uint32_t khz = thermal_lut_khz(rd(w, kRegFreqLut + 4 * level));
            if (khz > voted) voted = khz;
        }
        native_thermal_lmh[d][0] = running;
        native_thermal_lmh[d][1] = voted;
        native_thermal_lmh[d][2] = enable;
        native_thermal_lmh[d][3] = ctrl;
        for (unsigned i = 0; i < 3; ++i) native_thermal_lmh[d][4 + i] = rd(w, kRegNearIntrClr[i]);
        native_thermal_lmh[d][7] = gGicd.va ? (pending >> kLimitSpi[d] & 1) : 2;
        if (!enable || !measured) continue;
        thermal_limit &l = gLimit[d];
        thermal_limit_add(&l, busy[d], running, voted, native_thermal_now[THERMAL_GROUP_CPU_D0 + d]);
        native_thermal_limit[d][0] = (int32_t)l.busy;
        native_thermal_limit[d][1] = (int32_t)l.limited;
        native_thermal_limit[d][2] = l.limited_min;
        native_thermal_limit[d][3] = thermal_limit_limited_mean(&l);
        native_thermal_limit[d][4] = l.limited_max;
        native_thermal_limit[d][5] = thermal_limit_free_mean(&l);
        native_thermal_limit[d][6] = l.free_max;
        native_thermal_limit[d][7] = (int32_t)l.lowest_khz;
    }
}

IOLock *gBoostLock = nullptr;
IOLock *gBoostSnapLock = nullptr;
ShengThermalBoostSnapshot gBoostSnap = {};
uint8_t gXoTier = 0;

uint32_t readPanelOff() {
    const uint32_t internalOff =
        (&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0) ? 1u : 0u;
    const uint32_t extActive =
        (&native_external_display_active && __atomic_load_n(&native_external_display_active, __ATOMIC_ACQUIRE) != 0) ? 1u : 0u;
    return (internalOff && !extActive) ? 1u : 0u;
}

uint32_t readSleeping() {
    return (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0) ? 1u : 0u;
}

void publishBoostSnapshot(uint32_t sampleCount) {
    if (!gBoostLock) return;
    uint64_t doneNs = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &doneNs);
    const uint32_t effPeriodMs = gPeriodMs ? thermal_sampler_period_ms(gPeriodMs, 0u, readPanelOff()) : 0u;
    const int32_t xoMc = __atomic_load_n(&native_fuxi_xo_mc, __ATOMIC_ACQUIRE);
    const uint32_t xoTier = fuxi_thermal_xo_update(&gXoTier, xoMc);
    __atomic_store_n(&native_fuxi_xo_tier, xoTier, __ATOMIC_RELEASE);
    uint32_t pressure = &sheng_thermal_pressure_level
        ? __atomic_load_n(&sheng_thermal_pressure_level, __ATOMIC_ACQUIRE) : 0u;
    // MiCode kalama-thermal.dtsi xo-therm (78 C/8 C hyst -> APC1 + msm_gpu clamp; 80 C/10 C hyst -> critical).
    // Note: mdmss-0..3 (102/105 C) is modem-only in MiCode and must NOT throttle CPU/GPU.
    if (xoTier >= 2u) {
        if (pressure < 4u) pressure = 4u;
    } else if (xoTier >= 1u) {
        if (pressure < 3u) pressure = 3u;
    }
    IOLockLock(gBoostLock);
    gBoostSnap.sample_ns = doneNs;
    gBoostSnap.period_ms = effPeriodMs;
    gBoostSnap.sample_count = sampleCount;
    gBoostSnap.over_any = (native_thermal_over[0] | native_thermal_over[1] | native_thermal_over[2]) != 0 ? 1u : 0u;
    for (unsigned d = 0; d < 3; ++d) {
        gBoostSnap.cpu_mc[d] = native_thermal_now[THERMAL_GROUP_CPU_D0 + d];
        gBoostSnap.lmh_pending[d] = native_thermal_lmh[d][7];
    }
    gBoostSnap.gpu_mc = native_thermal_now[THERMAL_GROUP_GPU];
    gBoostSnap.mem_mc = native_thermal_mc[1][9];
    gBoostSnap.pressure_level = pressure;
    for (unsigned c = 0; c < kCpus; ++c) gBoostSnap.core_mc[c] = thermal_core_mc(native_thermal_mc, c);
    gBoostSnap.skin_mc = __atomic_load_n(&native_fuxi_skin_mc, __ATOMIC_ACQUIRE);
    gBoostSnap.xo_tier = xoTier;
    IOLockUnlock(gBoostLock);
}

void samplerThread(void *, wait_result_t) {
    bool wasSleeping = false;
    unsigned tickAccumMs = 500u;
    for (;;) {
        const uint32_t sleeping = readSleeping();
        const uint32_t panelOff = readPanelOff();
        const uint32_t period = thermal_sampler_period_ms(gPeriodMs, sleeping, panelOff);
        if (period == 0u) {
            wasSleeping = true;
            IOSleep(100);
            continue;
        }
        if (wasSleeping) {
            wasSleeping = false;
            gLastAbs = 0;
            tickAccumMs = 500u;
        }
        IOSleep(period);
        if (readSleeping()) {
            wasSleeping = true;
            continue;
        }
        sheng_thermal_sample();
        tickAccumMs += period;
        if (tickAccumMs >= 500u) {
            tickAccumMs = 0u;
            if (sheng_thermal_level_tick) sheng_thermal_level_tick();
        }
    }
}

}  // namespace

extern "C" bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *out) {
    if (!out) return false;
    IOLock *lock = __atomic_load_n(&gBoostSnapLock, __ATOMIC_ACQUIRE);
    if (!lock) return false;
    IOLockLock(lock);
    const ShengThermalBoostSnapshot copy = gBoostSnap;
    IOLockUnlock(lock);
    if (copy.sample_count == 0 || copy.sample_ns == 0) return false;
    *out = copy;
    return true;
}

extern "C" void sheng_thermal_sample(void) {
    if (!gReady || readSleeping() || __atomic_test_and_set(&gBusy, __ATOMIC_ACQUIRE)) return;
    sampleTemperatures();
    sampleDomains();
    const uint32_t count = native_thermal_info[1] + 1;
    native_thermal_info[1] = count;
    native_thermal_info[0] = 2;
    publishBoostSnapshot(count);
    __atomic_clear(&gBusy, __ATOMIC_RELEASE);
}

extern "C" void sheng_thermal_probe(void) {
    unsigned mode = 0, periodMs = 0, cpufreqBoost = 0;
    const bool hasThermal = PE_parse_boot_argn("thermal", &mode, sizeof(mode)) != 0;
    PE_parse_boot_argn("thermal-ms", &periodMs, sizeof(periodMs));
    if (!hasThermal && PE_parse_boot_argn("cpufreq-boost", &cpufreqBoost, sizeof(cpufreqBoost)) && cpufreqBoost)
        mode = 1;
    if (mode && !periodMs) periodMs = 100;
    if (!mode || gReady || native_thermal_info[0]) return;
    native_thermal_info[2] = (mode & 0xff) | periodMs << 8;
    for (unsigned c = 0; c < THERMAL_CONTROLLERS; ++c) {
        if (!mapWindow(gTm[c], thermal_tm_base[c])) {native_thermal_info[0] = 0x10 + c; return;}
        if (!mapWindow(gSrot[c], thermal_srot_base[c])) {native_thermal_info[0] = 0x13 + c; return;}
        native_thermal_info[3 + c] = rd(gSrot[c], THERMAL_SROT_VERSION);
        gCtrl[c] = rd(gSrot[c], THERMAL_SROT_CTRL);
        native_thermal_info[6 + c] = gCtrl[c];
        for (unsigned s = 0; s < THERMAL_SENSORS; ++s) native_thermal_mc[c][s] = THERMAL_NONE;
    }
    for (unsigned g = 0; g < THERMAL_GROUPS; ++g) {native_thermal_now[g] = THERMAL_NONE; native_thermal_peak[g] = THERMAL_NONE;}
    for (unsigned d = 0; d < 3; ++d) {
        mapWindow(gDomain[d], kDomainBase[d]);
        thermal_limit_init(&gLimit[d]);
        for (unsigned i = 2; i < 7; ++i) native_thermal_limit[d][i] = THERMAL_NONE;
    }
    mapWindow(gGicd, kGicd);
    gBoostLock = IOLockAlloc();
    gXoTier = 0;
    __atomic_store_n(&native_fuxi_xo_tier, 0u, __ATOMIC_RELEASE);
    if (periodMs) gPeriodMs = periodMs < 10 ? 10 : periodMs;
    native_thermal_info[0] = 1;
    gReady = true;
    sheng_thermal_sample();
    if (gBoostLock) __atomic_store_n(&gBoostSnapLock, gBoostLock, __ATOMIC_RELEASE);
    {
        char row[256];
        if (sheng_thermal_row(0, row, sizeof(row))) printf("[fuxi-thermal] %s (period=%u ms)\n", row, gPeriodMs);
    }
    if (periodMs) {
        thread_t thread = nullptr;
        if (kernel_thread_start(samplerThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    }
}

extern "C" unsigned sheng_thermal_row(unsigned index, char *row, unsigned size) {
    if (!gReady || !row || size < 2) return 0;
    if (index == 0) {
        int32_t now[THERMAL_GROUPS], peak[THERMAL_GROUPS];
        for (unsigned g = 0; g < THERMAL_GROUPS; ++g) {now[g] = native_thermal_now[g]; peak[g] = native_thermal_peak[g];}
        return thermal_row_groups(row, size, native_thermal_info[1], now, peak);
    }
    if (index == 1) {
        uint32_t lmh[3][8];
        for (unsigned d = 0; d < 3; ++d) for (unsigned i = 0; i < 8; ++i) lmh[d][i] = native_thermal_lmh[d][i];
        return thermal_row_lmh(row, size, lmh);
    }
    if (index == 2) {
        int32_t limit[3][8];
        for (unsigned d = 0; d < 3; ++d) for (unsigned i = 0; i < 8; ++i) limit[d][i] = native_thermal_limit[d][i];
        return thermal_row_limit(row, size, limit);
    }
    const unsigned c = index - 3;
    if (c >= THERMAL_CONTROLLERS) return 0;
    int32_t mc[THERMAL_SENSORS];
    for (unsigned s = 0; s < THERMAL_SENSORS; ++s) mc[s] = native_thermal_mc[c][s];
    return thermal_row_raw(row, size, c, native_thermal_info[3 + c], native_thermal_info[6 + c], native_thermal_over[c], mc);
}
