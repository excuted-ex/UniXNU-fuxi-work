/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CPU, L3, LLCC and DDR frequency tables of the Xiaomi 13 (fuxi, SM8550 v2) stock software, and the arithmetic that uses them.
 * Sources:
 *   [dt]  MiCode Xiaomi_Kernel_OpenSource fuxi device tree, qcom/kalama.dtsi and qcom/kalama-v2.dtsi; the DTB in vendor_boot.img of
 *         OS2.0.203.0.VMCCNXM has the same values.
 *   [src] MiCode Xiaomi_Kernel_OpenSource, branch fuxi-t-oss.
 *   [thermald] odm/etc/thermal-normal.conf and thermal-per-normal.conf of OS2.0.203.0.VMCCNXM, the thermal daemon's tables.
 *   [boot] vendor/bin/init.kernel.post_boot-kalama.sh, and [perf] vendor/etc/perf/perfboostsconfig.xml (Target kalama), of the
 *         same stock version.
 * Pure integer code without kernel dependencies. */
#ifndef FUXI_CPU_DCVS_H
#define FUXI_CPU_DCVS_H
#include <stdint.h>

#ifdef __APPLE__
#define FUXI_DCVS_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define FUXI_DCVS_RO_CONST
#endif

/* Frequency domains: 0 silver (CPU 0 to 2, A510), 1 gold (CPU 3 to 6, A715 and A710), 2 prime (CPU 7, X3). */
enum { FUXI_CPU_DOMAINS = 3 };

/* L3, LLCC and DDR frequency for a CPU's effective frequency, the cpufreq-memfreq tables of [dt] kalama-v2.dtsi qcom_memlat.
 * [src] drivers/soc/qcom/dcvs/memlat.c: the effective frequency is the CPU's cycles over the sampling time (calculate_sampling_stats),
 * and the first row whose CPU frequency is not below it applies (cpufreq_to_memfreq). The driver takes a CPU into account when its
 * instructions per cache miss are at most the monitor's ipm_ceil; without that count here every CPU is, which gives the highest
 * frequency the driver could ask for. */
struct fuxi_memlat_row { uint32_t cpu_khz, mem_khz; };

static const struct fuxi_memlat_row fuxi_memlat_l3_silver[] FUXI_DCVS_RO_CONST = {
    { 307200, 307200 }, { 441600, 384000 }, { 556800, 499200 }, { 787200, 729600 }, { 902400, 844800 }, { 1017600, 940800 },
    { 1113600, 1056000 }, { 1228800, 1152000 }, { 1344000, 1267200 }, { 1555200, 1478400 }, { 1900800, 1689600 }, { 2016000, 1804800 },
};
static const struct fuxi_memlat_row fuxi_memlat_l3_gold[] FUXI_DCVS_RO_CONST = {
    { 499200, 307200 }, { 614400, 499200 }, { 940800, 729600 }, { 1171200, 940800 }, { 1401600, 1056000 }, { 1651200, 1267200 },
    { 2054400, 1478400 }, { 2803200, 1689600 }, { 3398400, 1804800 },
};
static const struct fuxi_memlat_row fuxi_memlat_llcc_silver[] FUXI_DCVS_RO_CONST = {
    { 902400, 300000 }, { 1555200, 466000 }, { 2016000, 600000 },
};
static const struct fuxi_memlat_row fuxi_memlat_llcc_gold[] FUXI_DCVS_RO_CONST = {
    { 614400, 300000 }, { 1171200, 466000 }, { 1401600, 600000 }, { 1920000, 806000 }, { 2726400, 933000 }, { 3398400, 1066000 },
};
static const struct fuxi_memlat_row fuxi_memlat_ddr_silver[] FUXI_DCVS_RO_CONST = {
    { 1113600, 547000 }, { 1555200, 768000 }, { 2016000, 1555000 },
};
static const struct fuxi_memlat_row fuxi_memlat_ddr_gold[] FUXI_DCVS_RO_CONST = {
    { 614400, 547000 }, { 940800, 768000 }, { 1171200, 1555000 }, { 1401600, 1708000 }, { 1920000, 2736000 }, { 2726400, 3686000 },
    { 3398400, 4224000 },
};
/* The lowest row of the LLCC and DDR tables, voted while nothing asks for more ([src] memlat.c mon_min_freq). */
enum { FUXI_LLCC_MIN_KHZ = 300000, FUXI_DDR_MIN_KHZ = 547000 };

static inline uint32_t fuxi_memlat_lookup(const struct fuxi_memlat_row *rows, unsigned count, uint32_t cpu_khz)
{
    unsigned i = 0;
    while (i + 1u < count && rows[i].cpu_khz < cpu_khz) ++i;
    return rows[i].mem_khz;
}
#define FUXI_MEMLAT(table, cpu_khz) fuxi_memlat_lookup(table, (unsigned)(sizeof(table) / sizeof((table)[0])), cpu_khz)

struct fuxi_mem_request { uint32_t l3_khz, llcc_khz, ddr_khz; };

/* Raise the request to what one CPU of the domain asks for at this effective frequency. */
static inline void fuxi_memlat_add(struct fuxi_mem_request *r, unsigned domain, uint32_t cpu_khz)
{
    const uint32_t l3 = domain ? FUXI_MEMLAT(fuxi_memlat_l3_gold, cpu_khz) : FUXI_MEMLAT(fuxi_memlat_l3_silver, cpu_khz);
    const uint32_t llcc = domain ? FUXI_MEMLAT(fuxi_memlat_llcc_gold, cpu_khz) : FUXI_MEMLAT(fuxi_memlat_llcc_silver, cpu_khz);
    const uint32_t ddr = domain ? FUXI_MEMLAT(fuxi_memlat_ddr_gold, cpu_khz) : FUXI_MEMLAT(fuxi_memlat_ddr_silver, cpu_khz);
    if (l3 > r->l3_khz) r->l3_khz = l3;
    if (llcc > r->llcc_khz) r->llcc_khz = llcc;
    if (ddr > r->ddr_khz) r->ddr_khz = ddr;
}

/* A lower LLCC or DDR vote goes out once the higher one was not asked for this long (window_ms of the bandwidth monitors, stock
 * vendor/bin/init.kernel.post_boot-kalama.sh). */
#define FUXI_MEM_DOWN_HOLD_NS UINT64_C(40000000)

/* No temperature reading (THERMAL_NONE of ThermalProbe.h). */
#define FUXI_TEMP_NONE INT32_MIN

/* [thermald] VIRTUAL-SENSOR0, the case temperature: a weighted sum of four board thermistors and the battery, per mille, plus a
 * constant, in millidegrees Celsius. The names are the thermal zones of [dt] fuxi-sm8550.dtsi: pa_therm0 is AMUX_THM4 (0x147),
 * quiet_therm AMUX_THM1 (0x144), charger_therm0 AMUX_THM6 (0x149), cpu_therm AMUX_THM3 (0x146). */
static inline int32_t fuxi_skin_mc(int32_t pa0_mc, int32_t quiet_mc, int32_t charger0_mc, int32_t cpu_mc, int32_t battery_mc)
{
    const int64_t sum = 134ll * pa0_mc + 79ll * quiet_mc - 76ll * charger0_mc + 238ll * cpu_mc + 510ll * battery_mc;
    return (int32_t)(sum / 1000ll) + 3268;
}
/* [thermald] NORMAL-MONITOR-SENSOR0: the polling interval of the case temperature. */
static inline uint32_t fuxi_skin_poll_ms(int32_t skin_mc)
{
    if (skin_mc == FUXI_TEMP_NONE || skin_mc >= 35000) return 1000u;
    return skin_mc >= 30000 ? 5000u : 10000u;
}

/* [thermald] the *-SS-CPU0, -CPU3 and -CPU7 sections: the highest frequency of a domain by case temperature. A row applies from trig
 * on and until the temperature is back at clr; the hottest applying row wins. */
struct fuxi_skin_step { int32_t trig_mc, clr_mc; uint32_t khz; };
static const struct fuxi_skin_step fuxi_skin_silver[] FUXI_DCVS_RO_CONST = {
    { 45000, 43000, 1459200 }, { 48000, 46000, 1113600 },
};
static const struct fuxi_skin_step fuxi_skin_gold[] FUXI_DCVS_RO_CONST = {
    { 25000, 23000, 2592000 }, { 39000, 37000, 1920000 }, { 41000, 39000, 1651200 }, { 42000, 41000, 1286400 },
    { 43000, 42000, 1171200 }, { 45000, 44000, 1056000 }, { 46000, 45000, 940800 }, { 47000, 46000, 844800 },
    { 48000, 47000, 729600 }, { 50000, 48000, 614400 },
};
static const struct fuxi_skin_step fuxi_skin_prime[] FUXI_DCVS_RO_CONST = {
    { 25000, 23000, 2227200 }, { 39000, 37000, 1843200 }, { 41000, 39000, 1593600 }, { 42000, 41000, 1248000 },
    { 43000, 42000, 1132800 }, { 45000, 44000, 1132800 }, { 46000, 45000, 998400 }, { 47000, 46000, 864000 },
    { 48000, 47000, 729600 }, { 50000, 48000, 729600 },
};
/* The stock performance mode (thermal-per-normal.conf); its silver table equals the normal one. */
static const struct fuxi_skin_step fuxi_skin_perf_gold[] FUXI_DCVS_RO_CONST = {
    { 39000, 37000, 1920000 }, { 41000, 39000, 1651200 }, { 42000, 41000, 1286400 }, { 43000, 42000, 1171200 },
    { 45000, 44000, 940800 }, { 46000, 45000, 940800 }, { 47000, 46000, 844800 }, { 48000, 47000, 729600 }, { 50000, 48000, 614400 },
};
static const struct fuxi_skin_step fuxi_skin_perf_prime[] FUXI_DCVS_RO_CONST = {
    { 39000, 37000, 1843200 }, { 41000, 39000, 1593600 }, { 42000, 41000, 1248000 }, { 43000, 42000, 1132800 },
    { 45000, 44000, 1132800 }, { 46000, 45000, 998400 }, { 47000, 46000, 864000 }, { 48000, 47000, 729600 }, { 50000, 48000, 729600 },
};
/* [thermald] NORMAL-MONITOR-CCC: CPUs 3, 4 and 7 are taken away. */
enum { FUXI_SKIN_CCC_TRIG_MC = 50000, FUXI_SKIN_CCC_CLR_MC = 48000, FUXI_SKIN_CCC_CPUS = 0x98 };

struct fuxi_skin_state {
    uint16_t rows[FUXI_CPU_DOMAINS];    /* applying rows, one bit each */
    uint8_t performance, ccc;
};

static inline uint32_t fuxi_skin_rows(uint16_t *rows, const struct fuxi_skin_step *steps, unsigned count, int32_t skin_mc)
{
    uint32_t khz = 0u;
    for (unsigned i = 0; i < count; ++i) {
        if (skin_mc >= steps[i].trig_mc) *rows |= (uint16_t)(1u << i);
        else if (skin_mc <= steps[i].clr_mc) *rows &= (uint16_t)~(1u << i);
        if (*rows & (1u << i)) khz = steps[i].khz;
    }
    return khz;
}
#define FUXI_SKIN_ROWS(rows, steps, mc) fuxi_skin_rows(rows, steps, (unsigned)(sizeof(steps) / sizeof((steps)[0])), mc)

/* The frequency limits at a case temperature, 0 for none. Without a reading the limits are lifted. */
static inline void fuxi_skin_update(struct fuxi_skin_state *st, int32_t skin_mc, int performance, uint32_t khz[FUXI_CPU_DOMAINS])
{
    const uint8_t perf = performance ? 1u : 0u;
    if (st->performance != perf || skin_mc == FUXI_TEMP_NONE) {
        for (unsigned d = 0; d < FUXI_CPU_DOMAINS; ++d) st->rows[d] = 0u;
        st->performance = perf;
    }
    if (skin_mc == FUXI_TEMP_NONE) {
        st->ccc = 0u;
        for (unsigned d = 0; d < FUXI_CPU_DOMAINS; ++d) khz[d] = 0u;
        return;
    }
    khz[0] = FUXI_SKIN_ROWS(&st->rows[0], fuxi_skin_silver, skin_mc);
    khz[1] = perf ? FUXI_SKIN_ROWS(&st->rows[1], fuxi_skin_perf_gold, skin_mc) : FUXI_SKIN_ROWS(&st->rows[1], fuxi_skin_gold, skin_mc);
    khz[2] = perf ? FUXI_SKIN_ROWS(&st->rows[2], fuxi_skin_perf_prime, skin_mc) : FUXI_SKIN_ROWS(&st->rows[2], fuxi_skin_prime, skin_mc);
    if (skin_mc >= FUXI_SKIN_CCC_TRIG_MC) st->ccc = 1u;
    else if (skin_mc <= FUXI_SKIN_CCC_CLR_MC) st->ccc = 0u;
}

/* [dt] kalama-thermal.dtsi cpu-0-1, cpu-0-2 and cpu-1-*: a CPU is paused by its own sensors, silver from 110 C and the others from
 * 108 C, until it is below 100 C. CPU 0 has no such trip. Returns the paused CPUs, one bit each. */
enum { FUXI_CPUS = 8, FUXI_CPU_PAUSE_SILVER_MC = 110000, FUXI_CPU_PAUSE_MC = 108000, FUXI_CPU_RESUME_MC = 100000 };
static inline uint32_t fuxi_cpu_pause_update(uint32_t paused, const int32_t core_mc[FUXI_CPUS])
{
    for (unsigned c = 1; c < FUXI_CPUS; ++c) {
        const int32_t trip = c < 3u ? FUXI_CPU_PAUSE_SILVER_MC : FUXI_CPU_PAUSE_MC;
        if (core_mc[c] != FUXI_TEMP_NONE && core_mc[c] >= trip) paused |= 1u << c;
        else if (core_mc[c] == FUXI_TEMP_NONE || core_mc[c] < FUXI_CPU_RESUME_MC) paused &= ~(1u << c);
    }
    return paused;
}
/* [dt] kalama-thermal-overlay.dtsi xo-therm: APC1_pause and the five hotplug maps, CPUs 3 to 7. */
enum { FUXI_XO_PAUSE_CPUS = 0xf8 };

/* [dt] kalama-thermal.dtsi ddr zone, 90 C: the gold and prime limits go down one frequency per sample while the temperature rises and
 * back up one per sample while it falls below the trip ([src] drivers/thermal/gov_step_wise.c get_target_state), and DDR stays at
 * 2092.8 MHz or more (ddr_cdev state 5; [src] drivers/thermal/qcom/ddr_cdev.c votes it as a minimum). */
enum { FUXI_DDR_HOT_MC = 90000, FUXI_DDR_HOT_KHZ = 2092800 };
struct fuxi_ddr_hot_state { int32_t last_mc; uint32_t sample; uint8_t steps, hot, seen; };
static inline void fuxi_ddr_hot_update(struct fuxi_ddr_hot_state *st, uint32_t sample, int32_t mem_mc, unsigned max_steps)
{
    if (mem_mc == FUXI_TEMP_NONE) {
        st->steps = st->hot = st->seen = 0u;
        return;
    }
    if (st->seen && st->sample == sample) return;
    const int rising = !st->seen || mem_mc > st->last_mc, falling = st->seen && mem_mc < st->last_mc;
    if (mem_mc >= FUXI_DDR_HOT_MC) {
        if ((rising || !st->hot) && st->steps < max_steps) st->steps++;
        st->hot = 1u;
    } else if (falling) {
        if (st->steps) st->steps--;
        st->hot = 0u;
    }
    st->last_mc = mem_mc;
    st->sample = sample;
    st->seen = 1u;
}

/* The stock frequency governor "walt" ([src] kernel/sched/walt/cpufreq_walt.c), on per CPU busy shares over the sampling window.
 *   next = 1.25 x utilisation, utilisation in kHz of the domain (walt_map_util_freq, target load 80);
 *   a CPU at 90 % or more of the window counts as at least hispeed_freq (waltgov_walt_adjust, hispeed_load);
 *   while a related thread group is active the utilisation is at least that of rtg_boost_freq;
 *   the up and down rate limits are 0 ([boot]), so each window's answer is voted at once.
 * The stock window is 8 ms at 120 Hz and 16 ms at 60 Hz ([perf] Id 0x1094, 2 and 4 ticks of 4 ms). Its governor adds the tasks'
 * predicted demand; the CPU's own demand by the same rule stands in for it: the larger of the last window and the mean of the last
 * five ([src] walt.c update_history, WINDOW_STATS_MAX_RECENT_AVG, RAVG_HIST_SIZE 5). */
enum { FUXI_WALT_HIST = 5, FUXI_WALT_HISPEED_LOAD_PM = 900 };
/* [boot] scaling_min_freq and hispeed_freq (chip revision 2), cpufreq_walt.c DEFAULT_*_RTG_BOOST_FREQ. */
static const uint32_t fuxi_walt_min_khz[FUXI_CPU_DOMAINS] FUXI_DCVS_RO_CONST = { 556800, 537600, 748800 };
static const uint32_t fuxi_walt_hispeed_khz[FUXI_CPU_DOMAINS] FUXI_DCVS_RO_CONST = { 1267200, 1555200, 1728000 };
static const uint32_t fuxi_walt_rtg_khz[FUXI_CPU_DOMAINS] FUXI_DCVS_RO_CONST = { 1000000, 768000, 0 };
/* [perf] Id 0x1094 Type 120: the silver minimum while the display runs at 120 Hz. */
enum { FUXI_WALT_SILVER_120HZ_KHZ = 600000 };
/* Touch. [boot] input_boost_freq, silver only, for input_boost_ms after the event; [perf] Id 0x1080 Type 1 Fps 120, the scroll hint:
 * minimum frequencies and the L3 minimum. There is no scroll hint here, so a touch counts as one. */
enum { FUXI_TOUCH_BOOST_MS = 100, FUXI_TOUCH_L3_KHZ = 864000 };
static const uint32_t fuxi_touch_khz[FUXI_CPU_DOMAINS] FUXI_DCVS_RO_CONST = { 1228800, 1000000, 1000000 };
/* [boot] powerkey_input_boost_freq and _ms. */
enum { FUXI_WAKE_BOOST_MS = 400 };
static const uint32_t fuxi_wake_khz[FUXI_CPU_DOMAINS] FUXI_DCVS_RO_CONST = { 1785600, 2592000, 2476800 };

/* vendor/etc/perf/thermalbreakboostconfig.xml ScrollBoost, scene 0, balanced and performance mode: while scrolling the limits by case
 * temperature are at least these. An entry is used below the next one's temperature, the first one also below its own. */
struct fuxi_scroll_step { int32_t skin_mc; uint32_t khz[FUXI_CPU_DOMAINS]; };
static const struct fuxi_scroll_step fuxi_scroll_steps[] FUXI_DCVS_RO_CONST = {
    { 35000, { 1785600, 2457600, 2726400 } }, { 37000, { 1785600, 2323200, 2342400 } }, { 39000, { 1785600, 2188800, 2092800 } },
    { 41000, { 1785600, 2054400, 1843200 } }, { 43000, { 1785600, 1920000, 1593600 } }, { 45000, { 1459200, 1056000, 998400 } },
};
static inline void fuxi_scroll_raise(int32_t skin_mc, uint32_t khz[FUXI_CPU_DOMAINS])
{
    unsigned i = 0;
    while (i + 1u < sizeof(fuxi_scroll_steps) / sizeof(fuxi_scroll_steps[0]) && skin_mc >= fuxi_scroll_steps[i + 1u].skin_mc) ++i;
    for (unsigned d = 0; d < FUXI_CPU_DOMAINS; ++d)
        if (khz[d] && khz[d] < fuxi_scroll_steps[i].khz[d]) khz[d] = fuxi_scroll_steps[i].khz[d];
}

struct fuxi_walt_cpu { uint32_t util_khz[FUXI_WALT_HIST]; uint8_t at; };
/* Record one CPU's window: its busy share (per mille) at the frequency its domain ran. Returns the CPU's demand in kHz. */
static inline uint32_t fuxi_walt_demand(struct fuxi_walt_cpu *c, uint32_t busy_pm, uint32_t ran_khz)
{
    const uint32_t recent = (uint32_t)((uint64_t)ran_khz * busy_pm / 1000u);
    uint64_t sum = 0;
    c->util_khz[c->at] = recent;
    c->at = (uint8_t)((c->at + 1u) % FUXI_WALT_HIST);
    for (unsigned i = 0; i < FUXI_WALT_HIST; ++i) sum += c->util_khz[i];
    const uint32_t mean = (uint32_t)(sum / FUXI_WALT_HIST);
    return mean > recent ? mean : recent;
}
/* The frequency one CPU asks of its domain. */
static inline uint32_t fuxi_walt_next_khz(unsigned domain, uint32_t demand_khz, uint32_t busy_pm, int rtg_active)
{
    uint32_t khz = demand_khz + demand_khz / 4u;
    if (busy_pm >= FUXI_WALT_HISPEED_LOAD_PM && khz < fuxi_walt_hispeed_khz[domain]) khz = fuxi_walt_hispeed_khz[domain];
    if (rtg_active && khz < fuxi_walt_rtg_khz[domain]) khz = fuxi_walt_rtg_khz[domain];
    return khz;
}
#endif
