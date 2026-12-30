/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* An estimate of the CPUs' power, and a budget for it averaged over about a second (kern.fuxi_power_budget, mW, 0 = off).
 * The estimate is the stock kernel's energy model: coefficient x MHz x V^2 x busy share, with dynamic-power-coefficient of
 * kalama.dtsi (uW/MHz/V^2) and the voltages of the frequency hardware's own table (qcom-cpufreq-hw.c, reg_volt_lut 0x200). It leaves
 * out leakage, the caches, memory and the GPU.
 * The control follows the iPhone 17's settings (DeviceTree.v57ap, pmgr/clpc): a sustained power target instead of a frequency limit,
 * on filtered power, so that a short burst (an app launch, a scroll) runs at full speed and only a lasting load is slowed.
 * Pure integer code. Host test: package/tests/power_budget_host.c. */
#ifndef POWER_BUDGET_H
#define POWER_BUDGET_H
#include <stdint.h>

/* Frequency domains: 0 silver (CPU 0 to 2), 1 gold (CPU 3 to 6), 2 prime (CPU 7). */
enum { FUXI_PB_ONE = 65536, FUXI_PB_MIN = FUXI_PB_ONE / 4 };
#define FUXI_PB_TAU_NS 900000000ull             /* the filter of the power, 0.9 s */
#define FUXI_PB_GAIN_NS 2000000000ull           /* 100 % over the budget takes the whole range in 2 s */

struct fuxi_power_budget { uint64_t avg_uw; int64_t effort; };

static inline uint32_t fuxi_pb_cpu_uw(unsigned domain, uint32_t khz, uint32_t mv, uint32_t busy_pm)
{
    const uint64_t coefficient = domain == 0 ? 100 : domain == 1 ? 270 : 588;
    return (uint32_t)(coefficient * (khz / 1000u) * mv / 1000u * mv / 1000u * busy_pm / 1000u);
}

/* One window. Returns the share (Q16) of its highest frequency the gold and prime domains may use. */
static inline uint32_t fuxi_pb_step(struct fuxi_power_budget *s, uint32_t budget_mw, uint64_t ns, uint32_t uw)
{
    if (ns > 200000000ull) ns = 200000000ull;
    const int64_t delta = (int64_t)uw - (int64_t)s->avg_uw;
    s->avg_uw = (uint64_t)((int64_t)s->avg_uw + delta * (int64_t)ns / (int64_t)FUXI_PB_TAU_NS);
    if (!budget_mw) { s->effort = FUXI_PB_ONE; return FUXI_PB_ONE; }
    const int64_t budget = (int64_t)budget_mw * 1000;
    int64_t error = (budget - (int64_t)s->avg_uw) * FUXI_PB_ONE / budget;
    if (error < -FUXI_PB_ONE) error = -FUXI_PB_ONE;
    s->effort += error * (int64_t)(ns / 1000u) / (int64_t)(FUXI_PB_GAIN_NS / 1000u);
    if (s->effort > FUXI_PB_ONE) s->effort = FUXI_PB_ONE;
    if (s->effort < FUXI_PB_MIN) s->effort = FUXI_PB_MIN;
    return (uint32_t)s->effort;
}

/* The limit never goes under the frequencies the stock software still allows at 43 C (ThermalSkin.h): the UI stays usable. */
static inline uint32_t fuxi_pb_cap_khz(unsigned domain, uint32_t top_khz, uint32_t effort)
{
    if (domain == 0 || effort >= FUXI_PB_ONE) return 0;
    const uint32_t cap = (uint32_t)((uint64_t)top_khz * effort / FUXI_PB_ONE), low = domain == 1 ? 1171200u : 1132800u;
    return cap > low ? cap : low;
}
#endif
