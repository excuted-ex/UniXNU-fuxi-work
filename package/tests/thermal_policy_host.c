/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for ThermalPolicy.h, GpuDcvsPolicy.h, and CpuFreqSnapshot.h
 * (MiCode kalama-thermal.dtsi DDR 90/5, xo-therm 78/8 & 80/10 hysteresis, GPU 95/5 single-source-of-truth,
 * CPU E-first thermal shedding, SM8550 silicon curves, gold shed, and memory BCM tiering). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "ThermalPolicy.h"
#include "GpuDcvsPolicy.h"
#include "CpuFreqSnapshot.h"

static void test_ui_efficiency(void)
{
    assert(sheng_ui_frame_floor_pct(2, 100, 1, 160) == 60u && sheng_ui_frame_floor_pct(2, 40, 1, 160) == 40u);
    assert(sheng_ui_frame_floor_pct(1, 60, 1, 160) == 60u);
    assert(sheng_ui_frame_floor_pct(2, 100, 0, 160) == 100u && sheng_ui_frame_floor_pct(2, 100, 1, 250) == 100u);
    assert(sheng_ui_hid_floor_pct(1, 1, 160) == 75u && sheng_ui_hid_floor_pct(2, 1, 160) == 60u);
    assert(sheng_ui_hid_floor_pct(1, 0, 160) == 100u && sheng_ui_hid_floor_pct(2, 1, 250) == 100u);
    /* A scroll keeps the GPU 25 to 30 % busy: with the threshold at 60 % the floors stay in place. */
    assert(sheng_ui_floors_valid(604540u) && !sheng_ui_floors_valid(9999u) && !sheng_ui_floors_valid(1000000u));
    assert(sheng_ui_hid_floor_pct_ex(1, 1, 300, 604540u) == 45u && sheng_ui_hid_floor_pct_ex(2, 1, 300, 604540u) == 40u);
    assert(sheng_ui_hid_floor_pct_ex(2, 1, 600, 604540u) == 100u && sheng_ui_hid_floor_pct_ex(2, 0, 300, 604540u) == 100u);
    assert(sheng_ui_frame_floor_pct_ex(1, 60, 1, 300, 604540u) == 45u && sheng_ui_frame_floor_pct_ex(2, 100, 1, 300, 604540u) == 40u);
    assert(sheng_ui_frame_floor_pct_ex(0, 60, 1, 300, 604540u) == 60u);
    assert(sheng_ui_heat_cap_khz(0, 2016000, 99000, 1, 100) == 2016000u);
    assert(sheng_ui_heat_cap_khz(2, 2956800, 77999, 1, 100) == 2956800u);
    assert(sheng_ui_heat_cap_khz(2, 2956800, THERMAL_NONE, 1, 100) == 2956800u);
    assert(sheng_ui_heat_cap_khz(2, 2956800, 95000, 0, 100) == 2956800u);
    assert(sheng_ui_heat_cap_khz(1, 2803200, 95000, 1, 500) == 2803200u);
    assert(sheng_ui_heat_cap_khz(2, 1500000, 95000, 1, 100) == 1500000u);
    for (unsigned d = 1; d <= 2; ++d) {
        uint32_t prev = d == 2 ? 2956800u : 2803200u;
        for (int32_t mc = 60000; mc <= 115000; mc += 500) {
            const uint32_t cap = sheng_ui_heat_cap_khz(d, d == 2 ? 2956800u : 2803200u, mc, 1, 100);
            assert(cap <= prev && cap >= 1920000u);
            prev = cap;
        }
        assert(prev == 1920000u);
    }
}

static void test_cpu_thermal_caps(void)
{
    /* SM8550 non-turbo max kHz: d0=2016000, d1=2803200, d2=2956800, e_floor=768000 (MiCode / UniXNU-sheng). */
    assert(FUXI_THERM_BOOST_MAX_MC == 95000);
    assert(sheng_thermal_domain_cap_pct(0, 80000, 94999, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(1, 97999, 97999, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(2, 99999, 99999, 0, 0, 1, 0) == 100u);

    /* E-cluster (d0, separate VDD_APC0 rail) decoupled from VDD_APC1 p_lmh_active and mild p_hot_mc < 95 C. */
    assert(sheng_thermal_domain_cap_pct(0, 80000, 94999, 0, 1, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(0, 89999, 94999, 0, 1, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(0, 90000, 85000, 0, 0, 1, 0) == 89u);
    assert(sheng_thermal_domain_cap_pct(0, 80000, 95000, 0, 0, 1, 0) == 89u);
    assert(sheng_thermal_domain_cap_pct(0, 94000, 85000, 0, 0, 1, 0) == 83u);
    assert(sheng_thermal_domain_cap_pct(0, 80000, 98000, 0, 0, 1, 0) == 83u);
    assert(sheng_thermal_domain_cap_pct(0, 98000, 85000, 0, 0, 1, 0) == 73u);
    assert(sheng_thermal_domain_cap_pct(0, 80000, 102000, 0, 0, 1, 0) == 73u);

    /* Monotonicity across 60..115 C for d1 (98..106 -> 100..65%) and d2 (100..107 -> 100..65%). */
    uint32_t prev1 = 100u, prev2 = 100u;
    for (int32_t mc = 60000; mc <= 115000; mc += 500) {
        const uint32_t p1 = sheng_thermal_domain_cap_pct(1, mc, mc, 0, 0, 1, 0);
        const uint32_t p2 = sheng_thermal_domain_cap_pct(2, mc, mc, 0, 0, 1, 0);
        assert(p1 <= prev1 && p1 >= 65u);
        assert(p2 <= prev2 && p2 >= 65u);
        prev1 = p1;
        prev2 = p2;
    }
    assert(sheng_thermal_domain_cap_pct(1, 98000, 98000, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(1, 106000, 106000, 0, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(2, 100000, 100000, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(2, 107000, 107000, 0, 0, 1, 0) == 65u);

    /* MiCode kalama-thermal.dtsi ddr0-config hysteresis (90 C trip, < 85 C clear) + unconditional BCM tier cap. */
    int mem_active = 0;
    sheng_thermal_mem_update(&mem_active, 89999);
    assert(mem_active == 0);
    sheng_thermal_mem_update(&mem_active, 90000);
    assert(mem_active == 1);
    sheng_thermal_mem_update(&mem_active, 85000);
    assert(mem_active == 1);
    assert(sheng_thermal_domain_cap_pct(1, 70000, 70000, 0, 0, 1, mem_active) == 85u);
    assert(sheng_thermal_domain_cap_pct(2, 70000, 70000, 0, 0, 1, mem_active) == 85u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 70000, 0, 0, 1, mem_active) == 66u);
    struct sheng_mem_bcm_cap_state bcm_st = {0};
    assert(sheng_mem_bcm_effective_max_tier(&bcm_st, 0, 0, 0u, 0, 65000, mem_active, 0u, 2u) == 1u);
    assert(sheng_mem_bcm_effective_max_tier(&bcm_st, 1, 0, 0u, 0, 65000, mem_active, 0u, 2u) == 1u);
    sheng_thermal_mem_update(&mem_active, 84999);
    assert(mem_active == 0);
    assert(sheng_mem_bcm_effective_max_tier(&bcm_st, 1, 0, 0u, 0, 65000, mem_active, 0u, 2u) == 2u);

    /* Stateful pmk8550_xo_therm hysteresis (MiCode kalama-thermal.dtsi: 78 C/8 C hyst & 80 C/10 C hyst). */
    uint8_t xo_tier = 0u;
    assert(fuxi_thermal_xo_update(&xo_tier, 77999) == 0u && xo_tier == 0u);
    assert(fuxi_thermal_xo_update(&xo_tier, 78000) == 1u && xo_tier == 1u);
    assert(fuxi_thermal_xo_update(&xo_tier, 70000) == 1u && xo_tier == 1u);
    assert(fuxi_thermal_xo_update(&xo_tier, 69999) == 0u && xo_tier == 0u);
    assert(fuxi_thermal_xo_update(&xo_tier, 78000) == 1u && xo_tier == 1u);
    assert(fuxi_thermal_xo_update(&xo_tier, 80000) == 2u && xo_tier == 2u);
    assert(fuxi_thermal_xo_update(&xo_tier, 75000) == 2u && xo_tier == 2u);
    assert(fuxi_thermal_xo_update(&xo_tier, 70000) == 2u && xo_tier == 2u);
    assert(fuxi_thermal_xo_update(&xo_tier, 69999) == 0u && xo_tier == 0u);
    assert(fuxi_thermal_xo_update(&xo_tier, 80000) == 2u && xo_tier == 2u);
    assert(fuxi_thermal_xo_update(&xo_tier, THERMAL_NONE) == 0u && xo_tier == 0u);

    /* E-cluster never drops below spinlock-safe gEFloorKHz even under TRAPPING (3) or SLEEPING (4). */
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 108000, 108000, 3, 1, 1, 1) == 768000u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 110000, 110000, 4, 1, 1, 1) == 768000u);
    assert(sheng_thermal_domain_cap_pct(1, 80000, 80000, 3, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(2, 80000, 80000, 3, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(1, 80000, 80000, 4, 0, 1, 0) == 50u);
    assert(sheng_thermal_domain_cap_pct(2, 80000, 80000, 4, 0, 1, 0) == 50u);

    /* Verify d0 kHz headroom on 2016 MHz LUT: 100% < 95 C, 89% -> 1794.24, 83% -> 1673.28, 73% -> 1471.68. */
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 80000, 94000, 0, 1, 1, 0) == 2016000u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 80000, 95000, 0, 0, 1, 0) == 1794240u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 80000, 98000, 0, 0, 1, 0) == 1673280u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 80000, 102000, 0, 0, 1, 0) == 1471680u);

    /* Panel-off park mode OFF preserves all 8 cores (0xFFu). */
    assert(sheng_cpufreq_panel_off_rec_mask(SHENG_CPUFREQ_PANEL_PARK_OFF, 1u, SHENG_CPUFREQ_PANEL_PARK_HOLD_NS, 0, 1) == SHENG_CPU_MASK_ALL);
}

static void test_gpu_thermal_and_dcvs(void)
{
    /* Single-source-of-truth GpuDcvsPolicy.h: MiCode kalama-thermal.dtsi gpuss-0..7 (95 C / 5 C hyst). */
    const ShengGpuDcvsConfig base = sheng_gpu_dcvs_make_config(3u, 6u, 400u, true, 95u, 5u);
    ShengGpuDcvsConfig eff = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0u, false);
    assert(eff.max_mc == 95000 && eff.hyst_mc == 5000 && eff.max_level == 8u && eff.thermal_floor == 1u);

    ShengGpuDcvsState st = {0u, false, 0u};
    ShengGpuDcvsInput in = {
        .cur = 8u, .hold = 0u, .span_active = 1u, .active = true, .busy_active = true,
        .sum_busy = 14000000ull, .sum_ns = 16000000ull, .need_mhz = 680u, .peak_mhz = 680u,
        .run_ns = 0ull, .quiet_ns = 0ull, .disp_age_ns = 10000000ull,
        .touch_active = false, .wake_active = false, .gpu_mc = 89000
    };
    /* Normal SM8550 gaming equilibrium (89 C): zero premature throttling (full L8 = 680 MHz). */
    ShengGpuDcvsDecision d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(d.want == 8u && !d.warm_capped && !d.cooling_sample);

    /* Warm ramp band (90.7..94.9 C) eases smoothly without slamming to L1. */
    in.gpu_mc = 93000;
    d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(d.warm_capped && d.want >= 4u && d.want < 8u && !st.cooling);

    /* MiCode 95 C cooldown trip -> L1 (220 MHz), holds until <= 90 C (5 C hyst). */
    in.gpu_mc = 95000;
    d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(st.cooling && d.cooling_sample && d.want == 1u);
    in.gpu_mc = 91000;
    d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(st.cooling && d.want == 1u);
    in.gpu_mc = 90000;
    d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(!st.cooling && d.want == 8u);

    /* xo-therm pressure_level 3 (TRAPPING) clamps GPU to L2 (295 MHz); level 4 (SLEEPING) clamps to L1 (220 MHz). */
    ShengGpuDcvsConfig eff_trap = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 3u, true);
    assert(eff_trap.max_level == 2u && !eff_trap.allow_boost);
    in.gpu_mc = 70000;
    in.touch_active = true;
    d = sheng_gpu_dcvs_decide(&eff_trap, &in, &st);
    assert(d.want == 2u);
    ShengGpuDcvsConfig eff_sleep = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 4u, true);
    assert(eff_sleep.max_level == 1u && !eff_sleep.allow_boost);
    d = sheng_gpu_dcvs_decide(&eff_sleep, &in, &st);
    assert(d.want == 1u);

    /* A light idle display flip with no touch/busy demand must not boost to top. */
    in.cur = 1u;
    in.gpu_mc = 70000;
    in.active = false;
    in.busy_active = false;
    in.span_active = 0u;
    in.sum_busy = 0ull;
    in.sum_ns = 16000000ull;
    in.need_mhz = 0ull;
    in.peak_mhz = 0ull;
    in.run_ns = 0ull;
    in.quiet_ns = 500000000ull;
    in.disp_age_ns = 1000000ull;
    in.touch_active = false;
    in.wake_active = false;
    st = (ShengGpuDcvsState){0u, false, 0u};
    d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(d.want == eff.floor && !d.display_boosted);
    /* Touch boost holds the top level while touch_active. */
    in.touch_active = true;
    d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(d.want == 8u);
    /* With a touch_level the touch is a floor, and more load still raises the level. */
    {
        ShengGpuDcvsConfig soft = eff;
        ShengGpuDcvsInput t = in;
        soft.touch_level = 5u;
        t.cur = 5u; t.active = t.busy_active = true; t.span_active = 1u; t.quiet_ns = 0ull;
        t.sum_busy = 4000000ull; t.need_mhz = 300ull; t.peak_mhz = 300ull;
        st = (ShengGpuDcvsState){0u, false, 0u};
        assert(sheng_gpu_dcvs_decide(&soft, &t, &st).want == 5u);
        t.need_mhz = t.peak_mhz = 600ull;
        assert(sheng_gpu_dcvs_decide(&soft, &t, &st).want == 8u);
        st = (ShengGpuDcvsState){0u, false, 0u};
    }
    /* A genuine GPU job + recent display fence wait boosts and marks display_boosted. */
    in.touch_active = false;
    in.active = true;
    in.busy_active = true;
    in.span_active = 1u;
    in.sum_busy = 4000000ull;
    in.sum_ns = 16000000ull;
    in.quiet_ns = 0ull;
    in.disp_age_ns = 1000000ull;
    st = (ShengGpuDcvsState){0u, false, 0u};
    d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(d.want == 8u && d.display_boosted);
    in.disp_age_ns = 300000000ull;
    d = sheng_gpu_dcvs_decide(&eff, &in, &st);
    assert(d.want == 6u && !d.display_boosted);
}

static void test_snapshot_freshness(void)
{
    /* Exact / age <= max_age: fresh. */
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 7000000000ull, 2000000000ull) == 1);
    /* Stale (> max_age): rejected. */
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 7000000001ull, 2000000000ull) == 0);
    /* Small forward timestamp skew (sampler published concurrently after reader read clock): fresh <= 100 ms, rejected > 100 ms. */
    assert(sheng_thermal_snapshot_fresh(1, 5050000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5100000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5100000001ull, 5000000000ull, 2000000000ull) == 0);
    /* Missing sample_count or sample_ns: rejected. */
    assert(sheng_thermal_snapshot_fresh(0, 5000000000ull, 5000000000ull, 2000000000ull) == 0);
    assert(sheng_thermal_snapshot_fresh(1, 0ull, 5000000000ull, 2000000000ull) == 0);
}

static void test_d0_framing_cap(void)
{
    const uint32_t d0_max = 2016000u, e_floor = 768000u;
    /* Disabled, non-framing without gold_shed, or low d2 busy (< 500): uncapped 2016 MHz. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 0, 1, 950u, 1, 1, 1, 1u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 0, 950u, 1, 1, 1, 0u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 499u, 1, 1, 1, 1u) == d0_max);
    /* Normal unclipped framing (or latched gold_shed): 1344 MHz efficiency knee. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 0, 0, 0, 1u) == 1344000u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 0, 950u, 0, 0, 0, 1u) == 1344000u);
    /* Active d2 clipping or p_lmh_active: immediate 1017.6 MHz shed. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 1, 0, 0, 1u) == 1017600u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 0, 0, 1, 1u) == 1017600u);
    /* Severe d2 clip (< 92%): immediate 902.4 MHz shed, never violating spinlock-safe e_floor. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 1, 1, 1, 1u) == 902400u);
    assert(sheng_d0_framing_cap_khz(d0_max, 960000u, 1, 1, 950u, 1, 1, 1, 1u) == 960000u);
}

static void test_d1_lmh_cap(void)
{
    const uint32_t d1_max = 2803200u;
    /* Disabled, non-framing without gold_shed, or low d2 busy (< 500): never caps d1. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 0, 1, 950u, 1, 4u, 95000, 1u) == d1_max);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 0, 950u, 1, 4u, 95000, 0u) == d1_max);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 499u, 1, 4u, 95000, 1u) == d1_max);
    /* Brief !framing while gold_shed is still latched must NOT leak d1 back to 2803.2 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 0, 950u, 0, 1u, 80000, 1u) == 2323200u);
    /* R11: Stage-1 (0xBFu) or Stage-2 (0x9Fu) with active d2_clipped trims d1 1 OPP to 2054.4 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 1, 3u, 88000, 1u) == 2054400u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 1, 2u, 88000, 2u) == 2054400u);
    /* Framing + busy d2 (>= 500), cool + <= 1 hot Gold core + unclipped + no gold_shed: stays at 2803.2 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 84000, 0u) == d1_max);
    /* Unclipped gold_shed: <= 1 hot Gold core stays capped <= 2323.2 (cool) / 2188.8 (>= 85 C). */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 80000, 1u) == 2323200u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 85000, 1u) == 2188800u);
    /* <= 1 hot Gold core at >= 90 C (no gold_shed): trims 2.80 GHz over-voltage corner to 2457.6 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 90000, 0u) == 2457600u);
    /* 2 hot Gold cores cool -> base 2323.2 MHz; at >= 85 C -> tight 2188.8 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 550u, 0, 2u, 80000, 0u) == 2323200u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 550u, 0, 2u, 85000, 0u) == 2188800u);
    /* Without gold_shed: >= 3 hot Gold cores OR d2_clipped -> strict 2188.8 MHz floor. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 600u, 0, 3u, 75000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 500u, 1, 1u, 75000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 1785600u, 1, 1, 950u, 1, 4u, 95000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 0u, 1, 1, 950u, 0, 2u, 82000, 0u) == 2323200u);
}

static void test_gold_shed_policy(void)
{
    struct sheng_gold_shed_state st = {0};

    /* Disabled or not ready: never parks A710 cores. */
    assert(sheng_gold_shed_update(&st, 0u, 1, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);
    assert(sheng_gold_shed_update(&st, 1u, 0, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);

    /* Framing + low d2 busy (< 500) or <= 2 hot Gold cores unclipped: stays 0xFF. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 499u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 0, 0, 2u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);

    /* Mode 1 (R12 default, fixed Stage-1 0xBFu): enters Stage-1 (parks cpu6, 3 Gold + 1 Prime)
     * and NEVER escalates to 0x9Fu even under > 1.9 s sustained deep clipping! */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 900u, 0, 0, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);
    for (int i = 0; i < 120; ++i) {
        assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
        assert(st.active == 1u && st.stage2_clip_armed == 0u && st.stage2_clip_ns == 0ull);
    }

    /* Exit grace on default Mode 1: !framing decays 1.0 s hold smoothly; full 1.0 s decay restores 0xFFu. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 600000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 400000000ull);
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 400000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.hold_ns == 0ull);

    /* Mode 3 (opt-in adaptive 0xBFu <-> 0x9Fu): enters Stage-1 (0xBFu), stays 0xBFu under mild clipping. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 900u, 0, 0, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);
    for (int i = 0; i < 200; ++i) {
        assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 0, 3u, 0u, 8000000ull) == SHENG_CPU_MASK_SHED_A710_1);
        assert(st.active == 1u);
    }

    /* Mode 3: Single deep-clip sample after a 900 ms late wake ONLY arms; does NOT escalate on 1 sample! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 900000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.stage2_clip_armed == 1u && st.stage2_clip_ns == 0ull);
    /* Deep clipping (< 87% d2) for 799 ms stays Stage-1; crossing 800 ms escalates to last-resort Stage-2 (0x9Fu)! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 799000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 1000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_clip_armed == 0u && st.stage2_hold_ns == 1500000000ull);

    /* Mode 3 Stage-2 refreshes 1.5 s hold ONLY on actual clipping, and ALWAYS relaxes cleanly to Stage-1 (0xBFu)
     * after 1.5 s unclipped! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 0, 2u, 0u, 500000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.stage2_hold_ns == 1500000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 0, 0, 2u, 0u, 1499999999ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 0, 0, 2u, 0u, 1ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);

    /* Mode 3 adaptive Stage-2 exit-grace decay: alternating d2_busy < 400 and >= 400 while unclipped
     * MUST keep decaying stage2_hold_ns and relax 0x9Fu -> 0xBFu at 1.5 s total without freezing,
     * while continuous 1.0 s exit grace still restores 0xFFu cleanly. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.stage2_clip_armed == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1500000000ull && st.hold_ns == 1000000000ull);
    /* 800 ms at d2_busy=390 (< 400): both hold_ns (200 ms left) and stage2_hold_ns (700 ms left) decay. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 200000000ull && st.stage2_hold_ns == 700000000ull);
    /* 200 ms at d2_busy=450 unclipped: hold_ns refreshes to 1.0 s, stage2_hold_ns decays to 500 ms. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 450u, 0, 0, 2u, 0u, 200000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 1000000000ull && st.stage2_hold_ns == 500000000ull);
    /* 499 ms + 1 ms at d2_busy=390: reaches 1.5 s total unclipped -> relaxes cleanly 0x9Fu -> 0xBFu! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 499000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 1000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.stage2_hold_ns == 0ull && st.hold_ns == 500000000ull);
    /* Continuous 1.0 s !framing exit grace from fresh Stage-2 still restores 0xFFu directly at 1.0 s. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1500000000ull && st.hold_ns == 1000000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 0, 100u, 0, 0, 0u, 0u, 600000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 400000000ull && st.stage2_hold_ns == 900000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 0, 100u, 0, 0, 0u, 0u, 400000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.hold_ns == 0ull && st.stage2_hold_ns == 0ull);

    /* Mode 2 (forced Stage-2 0x9Fu) + PR #171 TRAPPING (pressure >= 3) restores 0xFFu IMMEDIATELY. */
    assert(sheng_gold_shed_update(&st, 2u, 1, 1, 750u, 1, 0, 1u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u);
    assert(sheng_gold_shed_update(&st, 2u, 1, 1, 950u, 1, 1, 4u, 3u, 8000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.stage2_clip_armed == 0u && st.hold_ns == 0ull && st.stage2_clip_ns == 0ull && st.stage2_hold_ns == 0ull);

    /* Mode 3 overflow-safety: armed deep-clip sample with UINT64_MAX dt_ns escalates cleanly without wraparound. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.stage2_clip_armed == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, UINT64_MAX) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_clip_armed == 0u);
}

static void test_idle_framing_and_mem_tier(void)
{
    /* Exact fb51eee w108 idle 60 Hz compositor signature (d0=8%, d1=24%, d2=4%, framing=1, boost=0):
     * MUST NOT trigger heavy_framing or pin L3/LPDDR5X at Tier 2! */
    assert(sheng_cpufreq_heavy_framing(1, 0, 240u, 40u, 380u) == 0);
    assert(sheng_cpufreq_mem_tier(1, 0, 0, 80u, 240u, 40u, 380u) == 0u);

    /* Casual tap with light load -> Tier 1 (not Tier 2 max DDR/L3). */
    assert(sheng_cpufreq_heavy_framing(1, 1, 120u, 40u, 250u) == 0);
    assert(sheng_cpufreq_mem_tier(1, 0, 1, 80u, 120u, 40u, 250u) == 1u);

    /* Genuine active rendering / gaming (framing=1 + d2>=35% or d1>=40% or sum>=180%) -> heavy_framing=1 + Tier 2. */
    assert(sheng_cpufreq_heavy_framing(1, 0, 200u, 350u, 700u) == 1);
    assert(sheng_cpufreq_heavy_framing(1, 0, 400u, 100u, 800u) == 1);
    assert(sheng_cpufreq_heavy_framing(1, 0, 300u, 250u, 1800u) == 1);
    assert(sheng_cpufreq_mem_tier(1, 1, 0, 200u, 350u, 400u, 1200u) == 2u);

    /* Display off always relaxes memory/L3 to Tier 0. */
    assert(sheng_cpufreq_mem_tier(0, 1, 1, 900u, 900u, 900u, 5000u) == 0u);
}

int main(void)
{
    test_ui_efficiency();
    test_cpu_thermal_caps();
    test_idle_framing_and_mem_tier();
    test_d0_framing_cap();
    test_d1_lmh_cap();
    test_gold_shed_policy();
    test_gpu_thermal_and_dcvs();
    test_snapshot_freshness();
    printf("PASS: thermal_policy_host (MiCode DDR 90/5, xo-therm 78/8 & 80/10, GPU 95/5 GpuDcvsPolicy, SM8550 CPU curves, gold shed)\n");
    return 0;
}
