// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for package/GpuDcvsPolicy.h:
//   - msm_gpu_devfreq (.polling_ms = 50) rolling-span anti-dilution on >= 50 ms idle-floor polls
//   - slow-poll (100 ms) -> fast-poll (16 ms / early wake) stale-slot eviction
//   - normal 3 x 16 ms (~48 ms) rolling span accumulation
//   - iOS vs macOS default gpu-dcvs-display-wake policy & active_gpu_render interaction
//   - thermal envelope, LowPower/PanelOff safety invariants, and poll-interval selection
// clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Ipackage \
//   package/tests/gpu_dcvs_policy_host.cpp -o gpu_dcvs_policy_host && ./gpu_dcvs_policy_host
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "../GpuDcvsPolicy.h"

namespace {

constexpr uint64_t kMs = 1000000ull;

ShengGpuDcvsConfig makeFuxiIosBase(unsigned displayWakeMode) {
    ShengGpuDcvsConfig cfg = sheng_gpu_dcvs_make_config(
        1u, 1u, 80u, displayWakeMode != SHENG_GPU_DISPLAY_WAKE_OFF, 95u, 5u);
    sheng_gpu_dcvs_set_display_wake_mode(&cfg, displayWakeMode);
    sheng_gpu_dcvs_set_cpuss_thermal_cap(&cfg, false);
    return cfg;
}

void test_fx_t13_floor_span_anti_dilution() {
    // Reproduce fx_t13: at idle floor (L1 = 220 MHz, sleepMs = 100 ms, gpu-dcvs-span = 3),
    // two 100 ms idle windows followed by an 81.3 ms burst in a 100 ms window must NOT be
    // diluted across prior idle windows (which produced sumNs = 300-350 ms -> 23% -> 119 MHz
    // and kept GPU stuck at L1 = 220 MHz).
    ShengGpuDcvsSpan span = {};
    sheng_gpu_dcvs_span_init(&span, 3u);

    ShengGpuDcvsSpanSample s0 = sheng_gpu_dcvs_span_record(&span, 0ull, 100ull * kMs, sheng_gpu_mhz[1], false);
    assert(s0.sum_ns == 100ull * kMs && s0.sum_busy == 0ull && s0.busy_pm == 0u && s0.need_mhz == 0ull);
    assert(s0.span_active == 0u);

    ShengGpuDcvsSpanSample s1 = sheng_gpu_dcvs_span_record(&span, 0ull, 100ull * kMs, sheng_gpu_mhz[1], false);
    assert(s1.sum_ns == 100ull * kMs && s1.sum_busy == 0ull && s1.busy_pm == 0u && s1.need_mhz == 0ull);
    assert(s1.span_active == 0u);

    const uint64_t burstNs = 81300000ull; // 81.3 ms busy out of 100 ms
    ShengGpuDcvsSpanSample s2 = sheng_gpu_dcvs_span_record(&span, burstNs, 100ull * kMs, sheng_gpu_mhz[1], true);
    assert(s2.sum_ns == 100ull * kMs);
    assert(s2.sum_busy == burstNs);
    assert(s2.busy_pm == 813u);
    // 81.3% * 220 MHz * 2 = 357.72 -> 357 MHz (vs diluted 119 MHz before fix).
    assert(s2.need_mhz == 357ull);
    assert(s2.span_active == 1u);

    // Decision engine must immediately ramp from L1 (220 MHz) to L4 (401 MHz: 357 * 1.1 = 392 MHz).
    const ShengGpuDcvsConfig base = makeFuxiIosBase(SHENG_GPU_DISPLAY_WAKE_OFF);
    const ShengGpuDcvsConfig cfg = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0u, true);
    ShengGpuDcvsState st = {};
    const ShengGpuDcvsInput in = {
        1u, 0u, s2.span_active, true, true,
        s2.sum_busy, s2.sum_ns, s2.need_mhz, s2.need_mhz, 0ull, 0ull, UINT64_MAX,
        false, false, 45000, 0u, 0u
    };
    const ShengGpuDcvsDecision dec = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    assert(dec.want == 4u); // L4 = 401 MHz
    assert(dec.reason == 2u);

    // Next fast-poll 16 ms tick at L4 (401 MHz) with 14 ms busy (87.5%) must evict the stale 100 ms
    // slow-poll slot instead of summing 116 ms and diluting the new L4 burst.
    ShengGpuDcvsSpanSample s3 = sheng_gpu_dcvs_span_record(&span, 14ull * kMs, 16ull * kMs, sheng_gpu_mhz[4], true);
    assert(s3.sum_ns == 16ull * kMs);
    assert(s3.sum_busy == 14ull * kMs);
    assert(s3.busy_pm == 875u);
    assert(s3.need_mhz == 701ull);
    assert(s3.span_active == 1u);

    const ShengGpuDcvsInput in2 = {
        4u, 1u, s3.span_active, true, true,
        s3.sum_busy, s3.sum_ns, s3.need_mhz, s3.need_mhz, 0ull, 0ull, UINT64_MAX,
        false, false, 46000, 0u, 0u
    };
    const ShengGpuDcvsDecision dec2 = sheng_gpu_dcvs_decide(&cfg, &in2, &st);
    assert(dec2.want == SHENG_GPU_TOP); // >= 85% busy -> L8 (680 MHz)
    assert(dec2.reason == 1u);
}

void test_slow_to_early_wake_transition() {
    // Idle 100 ms slow-poll followed by an early-wake 10 ms window with 8 ms busy (80%):
    // stale 100 ms idle slot must not dilute 8/10 ms down to 8/110 ms (7.2%).
    ShengGpuDcvsSpan span = {};
    sheng_gpu_dcvs_span_init(&span, 3u);

    (void)sheng_gpu_dcvs_span_record(&span, 0ull, 100ull * kMs, sheng_gpu_mhz[1], false);
    ShengGpuDcvsSpanSample s = sheng_gpu_dcvs_span_record(&span, 8ull * kMs, 10ull * kMs, sheng_gpu_mhz[1], true);
    assert(s.sum_ns == 10ull * kMs);
    assert(s.sum_busy == 8ull * kMs);
    assert(s.busy_pm == 800u);
    assert(s.need_mhz == 352ull);
    assert(s.span_active == 1u);
}

void test_fast_poll_three_window_span_preserved() {
    // Normal 16 ms polling (< 50 ms per window) preserves the full 3-window (~48 ms) rolling sum.
    ShengGpuDcvsSpan span = {};
    sheng_gpu_dcvs_span_init(&span, 3u);

    ShengGpuDcvsSpanSample s0 = sheng_gpu_dcvs_span_record(&span, 8ull * kMs, 16ull * kMs, sheng_gpu_mhz[4], true);
    assert(s0.sum_ns == 16ull * kMs && s0.sum_busy == 8ull * kMs && s0.busy_pm == 500u && s0.need_mhz == 401ull);
    assert(s0.span_active == 0x1u);

    ShengGpuDcvsSpanSample s1 = sheng_gpu_dcvs_span_record(&span, 4ull * kMs, 16ull * kMs, sheng_gpu_mhz[4], true);
    assert(s1.sum_ns == 32ull * kMs && s1.sum_busy == 12ull * kMs && s1.busy_pm == 375u);
    assert(s1.span_active == 0x3u);

    ShengGpuDcvsSpanSample s2 = sheng_gpu_dcvs_span_record(&span, 0ull, 16ull * kMs, sheng_gpu_mhz[4], false);
    assert(s2.sum_ns == 48ull * kMs && s2.sum_busy == 12ull * kMs && s2.busy_pm == 250u);
    assert(s2.need_mhz == 200ull); // (12 * 401 * 2) / 48 = 200.5 -> 200 MHz
    assert(s2.span_active == 0x6u);

    // 4th 16 ms window evicts slot 0 (8 ms) and keeps slots 1 + 2 + 3 = 48 ms.
    ShengGpuDcvsSpanSample s3 = sheng_gpu_dcvs_span_record(&span, 12ull * kMs, 16ull * kMs, sheng_gpu_mhz[6], true);
    assert(s3.sum_ns == 48ull * kMs);
    assert(s3.sum_busy == 16ull * kMs);
    assert(s3.busy_pm == 333u);
    assert(s3.span_active == 0x5u);

    // Exact boundary: 50 ms single window clears prior 16 ms slots.
    ShengGpuDcvsSpanSample s4 = sheng_gpu_dcvs_span_record(&span, 25ull * kMs, 50ull * kMs, sheng_gpu_mhz[6], true);
    assert(s4.sum_ns == 50ull * kMs && s4.sum_busy == 25ull * kMs && s4.busy_pm == 500u && s4.need_mhz == 550ull);
    assert(s4.span_active == 0x1u);

    // Clamping & reset safety.
    ShengGpuDcvsSpan clampSpan = {};
    sheng_gpu_dcvs_span_init(&clampSpan, 0u);
    assert(clampSpan.span == 1u);
    sheng_gpu_dcvs_span_init(&clampSpan, 99u);
    assert(clampSpan.span == SHENG_GPU_SPAN_MAX);
    ShengGpuDcvsSpanSample clamped = sheng_gpu_dcvs_span_record(&clampSpan, 30ull * kMs, 16ull * kMs, sheng_gpu_mhz[1], true);
    assert(clamped.sum_busy == 16ull * kMs && clamped.busy_pm == 1000u);
    sheng_gpu_dcvs_span_reset(&clampSpan);
    assert(clampSpan.at == 0u && clampSpan.active_mask == 0u && clampSpan.ns[0] == 0ull);
}

void test_ios_vs_macos_display_wake_defaults() {
    // iOS (!XNU_TARGET_OS_OSX) defaults to SHENG_GPU_DISPLAY_WAKE_ALWAYS (2);
    // macOS (XNU_TARGET_OS_OSX) keeps SHENG_GPU_DISPLAY_WAKE_DESKTOP (1).
    assert(sheng_gpu_dcvs_default_display_wake_mode(false) == SHENG_GPU_DISPLAY_WAKE_ALWAYS);
    assert(sheng_gpu_dcvs_default_display_wake_mode(true) == SHENG_GPU_DISPLAY_WAKE_DESKTOP);

    // iOS default: SpringBoard / MobileSafari / WebKit.GPU set active_gpu_render = true;
    // display_wake MUST stay enabled under normal AUTO / panel-on / nominal-thermal conditions.
    const ShengGpuDcvsConfig iosBase = makeFuxiIosBase(sheng_gpu_dcvs_default_display_wake_mode(false));
    assert(iosBase.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_ALWAYS);
    assert(iosBase.display_wake == true);

    const ShengGpuDcvsConfig iosRender = sheng_gpu_dcvs_effective_config_ex(
        &iosBase, SHENG_GPU_PM_AUTO, false, 0u, true);
    assert(iosRender.display_wake == true);
    assert(sheng_gpu_dcvs_eligible(&iosRender, false, 50000, 1u) == true);

    // Display-wait hint triggers immediate display-bound boost on iOS even while active_gpu_render = true.
    ShengGpuDcvsState st = {};
    const ShengGpuDcvsInput dispIn = {
        1u, 0u, 1u, true, true,
        5ull * kMs, 16ull * kMs, 137ull, 137ull, 0ull, 0ull, 4ull * kMs,
        false, false, 50000, 0u, 0u
    };
    const ShengGpuDcvsDecision dispDec = sheng_gpu_dcvs_decide(&iosRender, &dispIn, &st);
    assert(dispDec.want == SHENG_GPU_TOP);
    assert(dispDec.reason == 1u);
    assert(dispDec.display_boosted == true);

    // Safety overrides still disable display_wake on iOS (LowPower, PanelOff, Thermal >= 1).
    assert(sheng_gpu_dcvs_effective_config_ex(&iosBase, SHENG_GPU_PM_LOW_POWER, false, 0u, true).display_wake == false);
    assert(sheng_gpu_dcvs_effective_config_ex(&iosBase, SHENG_GPU_PM_AUTO, true, 0u, true).display_wake == false);
    assert(sheng_gpu_dcvs_effective_config_ex(&iosBase, SHENG_GPU_PM_AUTO, false, 1u, true).display_wake == false);
    assert(sheng_gpu_dcvs_effective_config_ex(&iosBase, SHENG_GPU_PM_AUTO, false, 3u, true).display_wake == false);

    // macOS default (DESKTOP): active_gpu_render = true suppresses display_wake; desktop idle keeps it on.
    const ShengGpuDcvsConfig macBase = makeFuxiIosBase(sheng_gpu_dcvs_default_display_wake_mode(true));
    assert(sheng_gpu_dcvs_effective_config_ex(&macBase, SHENG_GPU_PM_AUTO, false, 0u, true).display_wake == false);
    assert(sheng_gpu_dcvs_effective_config_ex(&macBase, SHENG_GPU_PM_AUTO, false, 0u, false).display_wake == true);

    // Explicit boot-arg opt-out (SHENG_GPU_DISPLAY_WAKE_OFF) always disables display_wake.
    const ShengGpuDcvsConfig offBase = makeFuxiIosBase(SHENG_GPU_DISPLAY_WAKE_OFF);
    assert(sheng_gpu_dcvs_effective_config_ex(&offBase, SHENG_GPU_PM_AUTO, false, 0u, false).display_wake == false);
}

void test_poll_intervals_and_thermal_envelope() {
    assert(sheng_gpu_dcvs_poll_ms(false, false, false) == 16u);
    assert(sheng_gpu_dcvs_poll_ms(false, true, false) == 8u);
    assert(sheng_gpu_dcvs_poll_ms(false, true, true) == 16u);
    assert(sheng_gpu_dcvs_poll_ms(true, false, false) == 100u);
    assert(sheng_gpu_dcvs_poll_ms(true, true, false) == 250u);

    // Verify 95 C cooldown -> L1 and 90 C resume hysteresis remain intact.
    const ShengGpuDcvsConfig base = makeFuxiIosBase(SHENG_GPU_DISPLAY_WAKE_ALWAYS);
    const ShengGpuDcvsConfig cfg = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0u, true);
    ShengGpuDcvsState st = {};
    ShengGpuDcvsInput hotIn = {
        8u, 0u, 7u, true, true,
        15ull * kMs, 16ull * kMs, 1200ull, 1200ull, 0ull, 0ull, UINT64_MAX,
        false, false, 95000, 0u, 0u
    };
    ShengGpuDcvsDecision dec = sheng_gpu_dcvs_decide(&cfg, &hotIn, &st);
    assert(st.cooling && dec.cooling_sample && dec.want == 1u);

    hotIn.cur = 1u;
    hotIn.gpu_mc = 91000;
    dec = sheng_gpu_dcvs_decide(&cfg, &hotIn, &st);
    assert(st.cooling && dec.want == 1u);

    hotIn.gpu_mc = 90000;
    dec = sheng_gpu_dcvs_decide(&cfg, &hotIn, &st);
    assert(!st.cooling && dec.want == SHENG_GPU_TOP);
}

void test_fx_t16_idle_compositor_no_wake_boost() {
    // Reproduce fx_t16 t=875s: dcvs L7 @ 0% busy max=1514us@220M under SHENG_GPU_DISPLAY_WAKE_ALWAYS.
    // Light 0-3% busy background compositor flips (sum_busy <= 1.5 ms across 48 ms, no touch)
    // must NOT trigger display_bound (L8) or wake_active (L7) boost; genuine GPU demand
    // (busy_pm >= 80 || sum_busy >= 4 ms || touch_active) must still boost immediately.
    const ShengGpuDcvsConfig iosBase = makeFuxiIosBase(SHENG_GPU_DISPLAY_WAKE_ALWAYS);
    const ShengGpuDcvsConfig cfg = sheng_gpu_dcvs_effective_config_ex(&iosBase, SHENG_GPU_PM_AUTO, false, 0u, false);
    ShengGpuDcvsState st = {};

    // Case 1: 1514 us busy across 48 ms (3.1% busy) with fresh display wait + wake_active=false -> stays L1.
    const ShengGpuDcvsInput lightFlip = {
        1u, 0u, 7u, true, true,
        1514000ull, 48ull * kMs, 14ull, 14ull, 0ull, 0ull, 4ull * kMs,
        false, false, 45000, 0u, 0u
    };
    ShengGpuDcvsDecision dec = sheng_gpu_dcvs_decide(&cfg, &lightFlip, &st);
    assert(dec.want == 1u);
    assert(!dec.display_boosted);

    // Case 2: 0% busy wake from 80 ms idle (wake_active=true, disp_age=4 ms) -> stays L1 (never L7!).
    const ShengGpuDcvsInput zeroWake = {
        1u, 0u, 1u, true, true,
        0ull, 16ull * kMs, 0ull, 0ull, 0ull, 0ull, 4ull * kMs,
        false, true, 45000, 0u, 0u
    };
    dec = sheng_gpu_dcvs_decide(&cfg, &zeroWake, &st);
    assert(dec.want == 1u);
    assert(!dec.display_boosted);

    // Case 3: Genuine demand via busy_pm >= 80 (1.4 ms / 16 ms = 87.5 pm) -> display_bound boosts to L8.
    const ShengGpuDcvsInput realBusy = {
        1u, 0u, 1u, true, true,
        1400000ull, 16ull * kMs, 38ull, 38ull, 0ull, 0ull, 4ull * kMs,
        false, false, 45000, 0u, 0u
    };
    dec = sheng_gpu_dcvs_decide(&cfg, &realBusy, &st);
    assert(dec.want == SHENG_GPU_TOP);
    assert(dec.display_boosted);

    // Case 4: Genuine demand via single heavy job >= 4 ms in a slow 100 ms window (42 pm) -> boosts to L8.
    const ShengGpuDcvsInput heavyJob = {
        1u, 0u, 1u, true, true,
        4200000ull, 100ull * kMs, 18ull, 18ull, 0ull, 0ull, 4ull * kMs,
        false, false, 45000, 0u, 0u
    };
    dec = sheng_gpu_dcvs_decide(&cfg, &heavyJob, &st);
    assert(dec.want == SHENG_GPU_TOP);
    assert(dec.display_boosted);

    // Case 5: Real wake_active with >= 80 pm demand (no display wait) -> boosts to L7 (615 MHz).
    const ShengGpuDcvsInput realWake = {
        1u, 0u, 1u, true, true,
        1500000ull, 16ull * kMs, 41ull, 41ull, 0ull, 0ull, UINT64_MAX,
        false, true, 45000, 0u, 0u
    };
    dec = sheng_gpu_dcvs_decide(&cfg, &realWake, &st);
    assert(dec.want == 7u && dec.reason == 6u);
}

// ShengGpuDevfreq: one decision every 50 ms, the top above 50 % load, no change above 40 %, else the level that gives 45 %; a touch
// does not raise it, a late frame does.
static void test_linux_governor() {
    ShengGpuDevfreq d = {};
    assert(sheng_gpu_devfreq_update(&d, 4u, 16 * kMs, 16 * kMs) == 4u);
    assert(sheng_gpu_devfreq_update(&d, 4u, 40 * kMs, 20 * kMs) == SHENG_GPU_TOP);
    assert(sheng_gpu_devfreq_update(&d, 6u, 50 * kMs, 22 * kMs) == 6u);
    assert(sheng_gpu_devfreq_update(&d, 8u, 50 * kMs, 10 * kMs) == 3u);   // 680 MHz x 20 % / 45 % = 302 MHz
    assert(sheng_gpu_devfreq_update(&d, 5u, 50 * kMs, 0) == 1u);
    ShengGpuDcvsConfig cfg = sheng_gpu_dcvs_make_config(1u, 1u, 80u, true, 95u, 5u);
    ShengGpuDcvsState st = {};
    ShengGpuDcvsInput in = {
        3u, 0u, 1u, true, true,
        3 * kMs, 16 * kMs, 130ull, 130ull, 0ull, 0ull, 0ull,
        true, true, 45000, 3u, 0u
    };
    ShengGpuDcvsDecision dec = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    assert(dec.want == 3u);
    in.boost_mhz = 696u;
    dec = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    assert(dec.want == SHENG_GPU_TOP && dec.reason == 6u);
}

// The secure world's governor: when it is asked, and what is decided without it.
void test_secure_governor() {
    ShengGpuTz tz = {};
    int steps = 9;
    assert(!sheng_gpu_tz_sample(&tz, 4u, true, 0, 4 * kMs, 2 * kMs, &steps) && steps == 0);    // less than 10 ms
    assert(sheng_gpu_tz_sample(&tz, 4u, true, 0, 6 * kMs, 3 * kMs, &steps));
    assert(tz.total_us == 10000u && tz.busy_us == 5000u);
    tz.total_us = tz.busy_us = 0;
    assert(!sheng_gpu_tz_sample(&tz, 4u, true, 0, 10 * kMs, kMs / 2, &steps));                  // below 1 ms of work: summed on
    assert(sheng_gpu_tz_sample(&tz, 4u, true, 0, 10 * kMs, kMs, &steps) && tz.total_us == 20000u);
    tz.total_us = tz.busy_us = 0;
    assert(!sheng_gpu_tz_sample(&tz, 4u, true, 0, 60 * kMs, 60 * kMs, &steps));                 // over 50 ms of work: the top, unasked
    assert(sheng_gpu_tz_level(4u, steps) == SHENG_GPU_TOP);
    assert(!sheng_gpu_tz_sample(&tz, 6u, false, 79 * kMs, 10 * kMs, 0, &steps) && steps == 0 && !tz.asleep);
    assert(!sheng_gpu_tz_sample(&tz, 6u, false, 80 * kMs, 10 * kMs, 0, &steps) && tz.asleep);
    assert(sheng_gpu_tz_level(6u, steps) == 1u);
    assert(!sheng_gpu_tz_sample(&tz, 1u, false, 200 * kMs, 100 * kMs, 0, &steps) && tz.asleep);
    assert(!sheng_gpu_tz_sample(&tz, 1u, true, 0, 100 * kMs, 5 * kMs, &steps) && !tz.asleep && tz.ns == 0u);
    assert(sheng_gpu_tz_level(2u, 5) == 1u && sheng_gpu_tz_level(7u, -5) == SHENG_GPU_TOP && sheng_gpu_tz_level(5u, 1) == 4u);
    // No boost for a touch, and the heat limit still holds above its answer.
    ShengGpuDcvsConfig cfg = sheng_gpu_dcvs_make_config(1, 1, 80, true, 95, 5);
    cfg.allow_boost = false;
    ShengGpuDcvsState st = {};
    ShengGpuDcvsInput in = {3u, 0u, 1u, true, true, 3 * kMs, 16 * kMs, 130ull, 130ull, 0ull, 0ull, 0ull, true, true, 45000, 2u, 0u};
    assert(sheng_gpu_dcvs_decide(&cfg, &in, &st).want == 2u);
    in.stock_want = SHENG_GPU_TOP;
    in.gpu_mc = 96000;
    assert(sheng_gpu_dcvs_decide(&cfg, &in, &st).want == 1u);
}

} // namespace

int main() {
    test_secure_governor();
    test_linux_governor();
    test_fx_t13_floor_span_anti_dilution();
    test_slow_to_early_wake_transition();
    test_fast_poll_three_window_span_preserved();
    test_ios_vs_macos_display_wake_defaults();
    test_poll_intervals_and_thermal_envelope();
    test_fx_t16_idle_compositor_no_wake_boost();
    std::printf("gpu_dcvs_policy_host: ok\n");
    return 0;
}
