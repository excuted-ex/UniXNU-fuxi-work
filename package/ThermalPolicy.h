/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure-C Xiaomi 13 (fuxi, SM8550) thermal & DCVS policy helpers aligned with MiCode fuxi
 * hardware limits. The CPU limits are in FuxiCpuDcvs.h. */
#ifndef SHENG_THERMAL_POLICY_H
#define SHENG_THERMAL_POLICY_H
#include <stdint.h>
#include "ThermalProbe.h"

#ifndef SHENG_THERMAL_RO_CONST
#ifdef __APPLE__
#define SHENG_THERMAL_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_THERMAL_RO_CONST
#endif
#endif

/* Official MiCode Xiaomi 13 (fuxi, kalama-thermal.dtsi / sm8550.dtsi) thermal ceilings (millidegrees C). */
enum {
    FUXI_THERM_BOOST_MAX_MC      = 95000,  /* SM8550 cpu-*-step / turbo ceiling (matches UniXNU-sheng) */
    FUXI_THERM_XO_WARN_MC        = 78000,  /* pmk8550_xo_therm passive throttle (hyst 8 C -> clears < 70 C) */
    FUXI_THERM_XO_WARN_HYST_MC   = 8000,
    FUXI_THERM_XO_CRIT_MC        = 80000,  /* pmk8550_xo_therm critical hotplug/clamp (hyst 10 C -> clears < 70 C) */
    FUXI_THERM_XO_CRIT_HYST_MC   = 10000,
    FUXI_THERM_GPU_CRIT_MC       = 95000,  /* kalama-thermal.dtsi gpuss-0..7 (hyst 5 C; enforced by GpuDcvsPolicy.h) */
    FUXI_THERM_MODEM_WARN_MC     = 102000, /* SDX70 MPSS passive ceiling (modem-only, does not clamp CPU/GPU) */
    FUXI_THERM_MODEM_CRIT_MC     = 105000  /* SDX70 MPSS critical ceiling (modem-only, does not clamp CPU/GPU) */
};

/* Check thermal snapshot freshness, tolerating <= 100 ms forward clock skew. */
static inline int sheng_thermal_snapshot_fresh(
    uint32_t sample_count,
    uint64_t sample_ns,
    uint64_t now_ns,
    uint64_t max_age_ns)
{
    if (!sample_count || !sample_ns) return 0;
    if (now_ns >= sample_ns) return (now_ns - sample_ns) <= max_age_ns;
    return (sample_ns - now_ns) <= 100000000ull;
}

/* Update stateful pmk8550_xo_therm hysteresis tier (MiCode kalama-thermal.dtsi xo-therm):
 *   tier 0: nominal
 *   tier 1: passive (trip 78 C, hyst 8 C -> clears < 70 C; maps to pressure >= 3 / APC1 + msm_gpu clamp)
 *   tier 2: critical (trip 80 C, hyst 10 C -> clears < 70 C; maps to pressure >= 4 / APC1 hotplug clamp)
 * An unreadable sensor (THERMAL_NONE) clears immediately so sleep/fault cannot hold a stale latch. */
static inline uint32_t fuxi_thermal_xo_update(uint8_t *tier, int32_t xo_mc)
{
    if (!tier) return 0u;
    if (xo_mc == THERMAL_NONE) {
        *tier = 0u;
        return 0u;
    }
    const int32_t crit_thr = (*tier >= 2u)
        ? (FUXI_THERM_XO_CRIT_MC - FUXI_THERM_XO_CRIT_HYST_MC)
        : FUXI_THERM_XO_CRIT_MC;
    const int32_t warn_thr = (*tier >= 1u)
        ? (FUXI_THERM_XO_WARN_MC - FUXI_THERM_XO_WARN_HYST_MC)
        : FUXI_THERM_XO_WARN_MC;
    if (xo_mc >= crit_thr) {
        *tier = 2u;
    } else if (xo_mc >= warn_thr) {
        *tier = 1u;
    } else {
        *tier = 0u;
    }
    return *tier;
}

/* Automatic PMIC thermal charging-bypass policy (via XM_PROP_SMART_CHG 0x70). */
typedef struct {
    uint8_t active;
    uint8_t hot_pending;
    uint64_t hot_since_ms;
} ShengBatteryThermalBypass;

static inline uint32_t sheng_battery_thermal_bypass_step(
    ShengBatteryThermalBypass *st,
    int enabled,
    uint32_t user_limit_pct,
    int external_connected,
    int soc_pct,
    int32_t max_soc_mc,
    int32_t batt_temp_mc,
    uint64_t now_ms)
{
    if (!st) return user_limit_pct;
    if (user_limit_pct != 0u) {
        st->active = 0u; st->hot_pending = 0u; st->hot_since_ms = 0u;
        return user_limit_pct;
    }
    if (!enabled || !external_connected || soc_pct < 0 || max_soc_mc == THERMAL_NONE) {
        st->active = 0u; st->hot_pending = 0u; st->hot_since_ms = 0u;
        return 0u;
    }
    if (!st->active) {
        const int batt_hot = (batt_temp_mc == THERMAL_NONE) || (batt_temp_mc >= 40000);
        if (soc_pct >= 60 && max_soc_mc >= 80000 && batt_hot) {
            if (!st->hot_pending) {
                st->hot_pending = 1u;
                st->hot_since_ms = now_ms;
            } else if (now_ms >= st->hot_since_ms && now_ms - st->hot_since_ms >= 30000u) {
                st->active = 1u;
                st->hot_pending = 0u;
            }
        } else {
            st->hot_pending = 0u; st->hot_since_ms = 0u;
        }
    } else if (soc_pct < 58 || max_soc_mc < 70000 ||
               (batt_temp_mc != THERMAL_NONE && batt_temp_mc < 36000)) {
        st->active = 0u; st->hot_pending = 0u; st->hot_since_ms = 0u;
    }
    return st->active ? 60u : 0u;
}

static inline uint32_t sheng_battery_thermal_bypass_step_v2(
    ShengBatteryThermalBypass *st,
    int enabled,
    uint32_t user_limit_pct,
    int external_connected,
    int soc_pct,
    int32_t max_soc_mc,
    int32_t batt_temp_mc,
    int32_t virtual_skin_mc,
    uint64_t now_ms)
{
    if (!st) return user_limit_pct;
    if (user_limit_pct != 0u) {
        st->active = 0u; st->hot_pending = 0u; st->hot_since_ms = 0u;
        return user_limit_pct;
    }
    if (!enabled || !external_connected || soc_pct < 0 ||
        (max_soc_mc == THERMAL_NONE && batt_temp_mc == THERMAL_NONE && virtual_skin_mc == THERMAL_NONE)) {
        st->active = 0u; st->hot_pending = 0u; st->hot_since_ms = 0u;
        return 0u;
    }
    if (!st->active) {
        const int soc_hot = (max_soc_mc != THERMAL_NONE) && (max_soc_mc >= 80000) &&
                            ((batt_temp_mc == THERMAL_NONE) || (batt_temp_mc >= 40000));
        const int charge_hot = ((virtual_skin_mc != THERMAL_NONE) && (virtual_skin_mc >= 44000)) ||
                               ((batt_temp_mc != THERMAL_NONE) && (batt_temp_mc >= 45000));
        if (soc_pct >= 60 && (soc_hot || charge_hot)) {
            if (!st->hot_pending) {
                st->hot_pending = 1u;
                st->hot_since_ms = now_ms;
            } else if (now_ms >= st->hot_since_ms && now_ms - st->hot_since_ms >= 30000u) {
                st->active = 1u;
                st->hot_pending = 0u;
            }
        } else {
            st->hot_pending = 0u; st->hot_since_ms = 0u;
        }
    } else {
        const int soc_cool = (max_soc_mc == THERMAL_NONE) || (max_soc_mc < 70000) ||
                             ((batt_temp_mc != THERMAL_NONE) && (batt_temp_mc < 36000));
        const int skin_cool = (virtual_skin_mc == THERMAL_NONE) || (virtual_skin_mc < 40000);
        const int batt_cool = (batt_temp_mc == THERMAL_NONE) || (batt_temp_mc < 41000);
        if (soc_pct < 58 || (soc_cool && skin_cool && batt_cool)) {
            st->active = 0u; st->hot_pending = 0u; st->hot_since_ms = 0u;
        }
    }
    return st->active ? 60u : 0u;
}

static inline uint32_t sheng_battery_thermal_bypass_update(
    uint8_t *active,
    int enabled,
    uint32_t user_limit_pct,
    int external_connected,
    int soc_pct,
    int32_t max_soc_mc)
{
    if (!active) return user_limit_pct;
    if (user_limit_pct != 0u) { *active = 0u; return user_limit_pct; }
    if (!enabled || !external_connected || soc_pct < 0 || max_soc_mc == THERMAL_NONE) {
        *active = 0u;
        return 0u;
    }
    if (!*active) {
        if (soc_pct >= 60 && max_soc_mc >= 80000) *active = 1u;
    } else if (soc_pct < 58 || max_soc_mc < 70000) {
        *active = 0u;
    }
    return *active ? 60u : 0u;
}

/* GPU DCVS thermal policy (MiCode gpuss-0..7 95 C / 5 C hyst + xo-therm pressure_level >= 3)
 * lives solely in GpuDcvsPolicy.h to avoid diverging duplicate policy tables. */
#endif
