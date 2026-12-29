/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for ThermalPolicy.h and GpuDcvsPolicy.h
 * (xo-therm 78/8 & 80/10 hysteresis, GPU 95/5 single-source-of-truth). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "ThermalPolicy.h"
#include "GpuDcvsPolicy.h"

static void test_xo_tier(void)
{
    assert(FUXI_THERM_BOOST_MAX_MC == 95000);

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

int main(void)
{
    test_xo_tier();
    test_gpu_thermal_and_dcvs();
    test_snapshot_freshness();
    printf("PASS: thermal_policy_host (xo-therm 78/8 & 80/10, GPU 95/5 GpuDcvsPolicy)\n");
    return 0;
}
