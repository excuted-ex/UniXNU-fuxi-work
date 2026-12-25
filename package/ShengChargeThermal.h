/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Charging thermal controller for Xiaomi 13 (fuxi, SM8550):
 *   - 67 W wired MiPPS (12.2 A battery-side FCC ceiling) + 50 W Qi wireless coil protection
 *   - Weighted skin temperature from ADSP battery + PM8550/PM8550B/PMK8550 ADC5 Gen3 NTCs
 *     (pm8550_msm_therm, pmk8550_xo_therm, pm8550_charger_therm0, pm8550b_wifi_therm) with
 *     10 C glitch filter and fail-safe fallback to ADSP battery temperature
 *   - 12-step hysteresis map -> ADSP BATT_CHG_CTRL_LIM (prop 10, level 0..15)
 *   - Incremental PID -> ADSP BATT_CONSTANT_CURRENT (prop 12, 300..12200 mA in uA)
 *   - Pack JEITA (45/46/47 C), USB-C NTC (60/55 C), and 50 W Qi wireless coil NTC (54/49 C) backstops
 *   - Disconnect reset (level = 0, FCC = 12.2 A).
 *
 * Pure freestanding C11/C++17 header: integer-only arithmetic, zero heap allocations. */
#ifndef SHENG_CHARGE_THERMAL_H
#define SHENG_CHARGE_THERMAL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__APPLE__) && defined(KERNEL)
#define SHENG_CT_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_CT_RO_CONST
#endif

enum {
    SHENG_CT_TEMP_NONE           = (int32_t)(-2147483647 - 1),
    SHENG_CT_POLL_MS             = 2000u,
    SHENG_CT_FCC_DEFAULT_UA      = 12200000u, /* 67 W MiPPS / 1S 4500 mAh peak FCC */
    SHENG_CT_FCC_MIN_UA          = 300000u,
    SHENG_CT_FCC_QUANT_UA        = 100000u,
    SHENG_CT_FCC_DEADBAND_UA     = 200000u,
    SHENG_CT_GLITCH_DELTA_MC     = 10001,
    SHENG_CT_GLITCH_MAX_SKIPS    = 2u,
    SHENG_CT_TGAME_GPU_ENTER_PM  = 450u,
    SHENG_CT_TGAME_GPU_EXIT_PM   = 250u,
    SHENG_CT_TGAME_DWELL_MS      = 30000u,
    SHENG_CT_MONITOR_LEVELS      = 12u,
    SHENG_CT_SIC_NORMAL_LEVELS   = 9u,
    SHENG_CT_SIC_CHGONLY_LEVELS  = 9u,
    SHENG_CT_SIC_TGAME_LEVELS    = 10u,
    SHENG_CT_MAX_THERMAL_LEVEL   = 15u
};

enum {
    SHENG_CT_PROFILE_NORMAL   = 0u,
    SHENG_CT_PROFILE_CHG_ONLY = 1u,
    SHENG_CT_PROFILE_TGAME    = 2u
};

typedef struct {
    int32_t trig_mc;
    int32_t clr_mc;
    uint16_t target; /* screen_on ? target / 100 : target % 100 */
} ShengCtMonitorStep;

typedef struct {
    int32_t trig_mc;
    int32_t clr_mc;
    int32_t target_mc;
    int32_t ks;
    int32_t ki;
    int32_t kc;
    uint32_t max_ma;
    uint32_t min_ma;
} ShengCtSicStep;

typedef struct {
    int32_t battery_mc;    /* SHENG_CT_TEMP_NONE if unavailable */
    int32_t quiet_mc;      /* pm8550_msm_therm (0x144) */
    int32_t cpu_mc;        /* pm8550_wlan_therm / cpu_therm (0x146) */
    int32_t wifi_mc;       /* pm8550b_wifi_therm (0x74d) */
    int32_t charger0_mc;   /* pm8550_charger_therm0 (0x149) */
    int32_t usb_mc;        /* pm8550b_usb_therm (0x747) */
    int32_t wls_mc;        /* pm8550b_wls_therm (0x749, 50 W Qi coil) */
    uint8_t board_valid;
    uint8_t usb_valid;
    uint8_t wls_valid;
    uint8_t external;
    uint8_t panel_off;
    uint32_t gpu_busy_pm;
    uint32_t dt_ms;
    uint32_t max_level;
} ShengCtInput;

typedef struct {
    uint8_t active;
    uint8_t profile;
    uint8_t has_virtual;
    uint8_t sensor_fallback;
    uint8_t glitch_streak;
    uint8_t sic_hist_valid;
    uint8_t jeita_tier;
    uint8_t usb_hot;
    uint8_t wls_hot;
    int32_t virtual_mc;
    int32_t hist_mc[3];
    uint16_t monitor_flags;
    uint16_t sic_flags;
    uint32_t game_enter_ms;
    uint32_t game_exit_ms;
    uint32_t sic_fcc_ua;
    uint32_t applied_fcc_ua;
    uint8_t applied_level;
    uint8_t need_reset_send;
} ShengChargeThermal;

typedef struct {
    int32_t virtual_mc;
    uint8_t profile;
    uint8_t sensor_fallback;
    uint8_t jeita_tier;
    uint8_t usb_hot;
    uint8_t wls_hot;
    uint8_t thermal_level;
    uint32_t fcc_ua;
    uint8_t write_due;
} ShengCtOutput;

/* Compact handheld [MONITOR-BAT] table for Xiaomi 13 (fuxi). */
static const ShengCtMonitorStep kShengCtMonitorBat[SHENG_CT_MONITOR_LEVELS] SHENG_CT_RO_CONST = {
    { 33000, 31000,  300u },
    { 34000, 33000,  700u },
    { 35000, 34000,  700u },
    { 37000, 35000,  800u },
    { 38500, 37000,  900u },
    { 39000, 38500, 1000u },
    { 39500, 39300, 1000u },
    { 41000, 40000, 1100u },
    { 42000, 41000, 1300u },
    { 43000, 42000, 1400u },
    { 44000, 43000, 1400u },
    { 45000, 44000, 1500u },
};

/* fuxi 67 W normal screen-on curve (12.2 A max FCC -> 300 mA safety floor). */
static const ShengCtSicStep kShengCtSicNormal[SHENG_CT_SIC_NORMAL_LEVELS] SHENG_CT_RO_CONST = {
    { 15000, 14000,     0,        0,      0, 0, 12200u, 12200u },
    { 33500, 29000, 34700,        0,      0, 0, 12200u, 12200u },
    { 35500, 34500, 36000,  8000000, 500000, 0, 12200u,  5500u },
    { 38000, 37000, 38800,  8000000, 500000, 0, 10000u,  4500u },
    { 39500, 39000, 40000,  8000000, 500000, 0,  8000u,  3200u },
    { 40500, 39700, 42500,  8000000, 500000, 0,  5000u,  2200u },
    { 43500, 43000, 43500,  8000000, 500000, 0,  1000u,  1000u },
    { 44500, 44000, 44500,  8000000, 500000, 0,   500u,   500u },
    { 45500, 45000, 45500,  8000000, 500000, 0,   300u,   300u },
};

/* fuxi 67 W / 50 W screen-off charging-only curve. */
static const ShengCtSicStep kShengCtSicChgOnly[SHENG_CT_SIC_CHGONLY_LEVELS] SHENG_CT_RO_CONST = {
    { 15000, 14000,     0,        0,      0, 0, 12200u, 12200u },
    { 33500, 29000, 34500,        0,      0, 0, 11000u, 11000u },
    { 35500, 34500, 37100,  8000000, 500000, 0, 10000u,  5000u },
    { 38500, 37500, 39200,  8000000, 500000, 0,  8000u,  4200u },
    { 39500, 39000, 40000,  8000000, 500000, 0,  5500u,  2800u },
    { 40500, 39700, 42800,  8000000, 500000, 0,  3200u,  2500u },
    { 44000, 43500, 44000,  8000000, 500000, 0,  1000u,  1000u },
    { 45000, 44500, 45000,  8000000, 500000, 0,   500u,   500u },
    { 45500, 45000, 45500,  8000000, 500000, 0,   300u,   300u },
};

/* fuxi sustained 3D gaming curve (aggressive thermal shed to avoid skin heat soak). */
static const ShengCtSicStep kShengCtSicTgame[SHENG_CT_SIC_TGAME_LEVELS] SHENG_CT_RO_CONST = {
    { 15000, 14000,     0,        0,      0, 0, 12200u, 12200u },
    { 28000, 25000,     0,        0,      0, 0, 12200u, 12200u },
    { 30000, 29000,     0,        0,      0, 0, 12200u, 12200u },
    { 34000, 32500, 35500,        0,      0, 0, 10000u, 10000u },
    { 36000, 35000, 37500,  8000000, 500000, 0,  9000u,  6000u },
    { 38000, 37500, 39000,  8000000, 500000, 0,  6000u,  1000u },
    { 40500, 39500, 42000,  8000000, 500000, 0,  3000u,  1800u },
    { 43500, 42500, 43500,  8000000, 500000, 0,  2000u,  1200u },
    { 45000, 44500, 45000,  8000000, 500000, 0,  1200u,   600u },
    { 46000, 45500, 46000,  5000000, 500000, 0,   500u,   500u },
};

static inline void sheng_ct_init(ShengChargeThermal *st)
{
    if (!st) return;
    for (unsigned i = 0; i < sizeof(*st); ++i) ((uint8_t *)st)[i] = 0u;
    st->virtual_mc = SHENG_CT_TEMP_NONE;
    st->sic_fcc_ua = SHENG_CT_FCC_DEFAULT_UA;
    st->applied_fcc_ua = SHENG_CT_FCC_DEFAULT_UA;
}

/* Weighted skin estimate across battery + msm + charger0 + xo + wifi NTCs (battery fallback). */
static inline int32_t sheng_ct_virtual_raw_mc(const ShengCtInput *in, uint8_t *fallback_out)
{
    if (!in || in->battery_mc == SHENG_CT_TEMP_NONE) {
        if (fallback_out) *fallback_out = 1u;
        return SHENG_CT_TEMP_NONE;
    }
    if (!in->board_valid) {
        if (fallback_out) *fallback_out = 1u;
        return in->battery_mc;
    }
    if (fallback_out) *fallback_out = 0u;
    const int64_t weighted =
        450ll * (int64_t)in->battery_mc  +
        250ll * (int64_t)in->quiet_mc    +
        150ll * (int64_t)in->charger0_mc +
        100ll * (int64_t)in->cpu_mc      +
         50ll * (int64_t)in->wifi_mc;
    return (int32_t)(weighted / 1000ll);
}

static inline uint8_t sheng_ct_select_profile(ShengChargeThermal *st, const ShengCtInput *in)
{
    const uint32_t dt = in->dt_ms > 60000u ? 60000u : in->dt_ms;
    if (in->panel_off) {
        st->game_enter_ms = 0u;
        st->game_exit_ms = 0u;
        return SHENG_CT_PROFILE_CHG_ONLY;
    }
    if (st->profile == SHENG_CT_PROFILE_TGAME) {
        if (in->gpu_busy_pm < SHENG_CT_TGAME_GPU_EXIT_PM) {
            st->game_exit_ms += dt;
            if (st->game_exit_ms >= SHENG_CT_TGAME_DWELL_MS) {
                st->game_enter_ms = 0u;
                st->game_exit_ms = 0u;
                return SHENG_CT_PROFILE_NORMAL;
            }
        } else {
            st->game_exit_ms = 0u;
        }
        return SHENG_CT_PROFILE_TGAME;
    }
    if (in->gpu_busy_pm >= SHENG_CT_TGAME_GPU_ENTER_PM) {
        st->game_enter_ms += dt;
        st->game_exit_ms = 0u;
        if (st->game_enter_ms >= SHENG_CT_TGAME_DWELL_MS) {
            st->game_enter_ms = 0u;
            return SHENG_CT_PROFILE_TGAME;
        }
    } else {
        st->game_enter_ms = 0u;
    }
    return SHENG_CT_PROFILE_NORMAL;
}

static inline int sheng_ct_hyst_monitor(uint16_t *flags, int32_t temp_mc)
{
    uint16_t f = *flags;
    for (int i = (int)SHENG_CT_MONITOR_LEVELS - 1; i >= 0; --i) {
        if (temp_mc >= kShengCtMonitorBat[i].trig_mc)
            f |= (uint16_t)(1u << (unsigned)i);
        else if (temp_mc <= kShengCtMonitorBat[i].clr_mc)
            f &= (uint16_t)~(1u << (unsigned)i);
    }
    *flags = f;
    for (int i = (int)SHENG_CT_MONITOR_LEVELS - 1; i >= 0; --i) {
        if (f & (uint16_t)(1u << (unsigned)i)) return i;
    }
    return -1;
}

static inline int sheng_ct_hyst_sic(uint16_t *flags, const ShengCtSicStep *table, unsigned count, int32_t temp_mc)
{
    uint16_t f = *flags;
    for (int i = (int)count - 1; i >= 0; --i) {
        if (temp_mc >= table[i].trig_mc)
            f |= (uint16_t)(1u << (unsigned)i);
        else if (temp_mc <= table[i].clr_mc)
            f &= (uint16_t)~(1u << (unsigned)i);
    }
    *flags = f;
    for (int i = (int)count - 1; i >= 0; --i) {
        if (f & (uint16_t)(1u << (unsigned)i)) return i;
    }
    return -1;
}

static inline uint8_t sheng_ct_update_jeita(uint8_t cur_tier, int32_t battery_mc)
{
    static const int32_t kTrig[3] SHENG_CT_RO_CONST = { 45000, 46000, 47000 };
    static const int32_t kClr[3]  SHENG_CT_RO_CONST = { 43500, 44500, 45500 };
    if (battery_mc == SHENG_CT_TEMP_NONE) return 0u;
    uint8_t tier = 0u;
    for (unsigned i = 0; i < 3u; ++i) {
        const int32_t thr = (cur_tier > i) ? kClr[i] : kTrig[i];
        if (battery_mc < thr) break;
        tier = (uint8_t)(i + 1u);
    }
    return tier;
}

static inline uint32_t sheng_ct_quantize_fcc(uint32_t ua, uint32_t min_ua, uint32_t max_ua)
{
    if (ua <= min_ua) return min_ua;
    if (ua >= max_ua) return max_ua;
    uint32_t q = ((ua + SHENG_CT_FCC_QUANT_UA / 2u) / SHENG_CT_FCC_QUANT_UA) * SHENG_CT_FCC_QUANT_UA;
    if (q < min_ua) q = min_ua;
    if (q > max_ua) q = max_ua;
    return q;
}

static inline void sheng_ct_step(ShengChargeThermal *st, const ShengCtInput *in, ShengCtOutput *out)
{
    if (!st || !in || !out) return;
    out->virtual_mc = SHENG_CT_TEMP_NONE;
    out->profile = st->profile;
    out->sensor_fallback = st->sensor_fallback;
    out->jeita_tier = 0u;
    out->usb_hot = 0u;
    out->wls_hot = 0u;
    out->thermal_level = 0u;
    out->fcc_ua = SHENG_CT_FCC_DEFAULT_UA;
    out->write_due = 0u;

    if (!in->external) {
        const int had_control = st->active || st->need_reset_send ||
                                st->applied_level != 0u || st->applied_fcc_ua != SHENG_CT_FCC_DEFAULT_UA;
        sheng_ct_init(st);
        if (had_control) {
            out->thermal_level = 0u;
            out->fcc_ua = SHENG_CT_FCC_DEFAULT_UA;
            out->write_due = 1u;
        }
        return;
    }

    uint8_t fallback = 0u;
    const int32_t raw_virtual = sheng_ct_virtual_raw_mc(in, &fallback);
    if (raw_virtual == SHENG_CT_TEMP_NONE) return;
    if (st->has_virtual) {
        int32_t diff = raw_virtual - st->virtual_mc;
        if (diff < 0) diff = -diff;
        if (diff >= SHENG_CT_GLITCH_DELTA_MC && st->glitch_streak < SHENG_CT_GLITCH_MAX_SKIPS) {
            st->glitch_streak++;
        } else {
            st->virtual_mc = raw_virtual;
            st->sensor_fallback = fallback;
            st->glitch_streak = 0u;
        }
    } else {
        st->virtual_mc = raw_virtual;
        st->sensor_fallback = fallback;
        st->has_virtual = 1u;
        st->glitch_streak = 0u;
    }

    const uint8_t next_profile = sheng_ct_select_profile(st, in);
    if (!st->active || next_profile != st->profile) {
        st->profile = next_profile;
        st->sic_flags = 0u;
        st->sic_hist_valid = 0u;
        st->active = 1u;
    }

    const int mon_idx = sheng_ct_hyst_monitor(&st->monitor_flags, st->virtual_mc);
    uint32_t max_lvl = (in->max_level >= 1u && in->max_level <= SHENG_CT_MAX_THERMAL_LEVEL)
                       ? in->max_level : SHENG_CT_MAX_THERMAL_LEVEL;
    uint32_t level = 0u;
    if (mon_idx >= 0 && st->profile == SHENG_CT_PROFILE_NORMAL) {
        level = (uint32_t)(kShengCtMonitorBat[mon_idx].target / 100u);
    }

    const ShengCtSicStep *sic_table = kShengCtSicNormal;
    unsigned sic_count = SHENG_CT_SIC_NORMAL_LEVELS;
    if (st->profile == SHENG_CT_PROFILE_CHG_ONLY) {
        sic_table = kShengCtSicChgOnly;
        sic_count = SHENG_CT_SIC_CHGONLY_LEVELS;
    } else if (st->profile == SHENG_CT_PROFILE_TGAME) {
        sic_table = kShengCtSicTgame;
        sic_count = SHENG_CT_SIC_TGAME_LEVELS;
    }

    if (!st->sic_hist_valid) {
        st->hist_mc[0] = st->hist_mc[1] = st->hist_mc[2] = st->virtual_mc;
        st->sic_hist_valid = 1u;
    } else {
        st->hist_mc[2] = st->hist_mc[1];
        st->hist_mc[1] = st->hist_mc[0];
        st->hist_mc[0] = st->virtual_mc;
    }

    const int sic_idx = sheng_ct_hyst_sic(&st->sic_flags, sic_table, sic_count, st->virtual_mc);
    uint32_t min_ua = SHENG_CT_FCC_DEFAULT_UA;
    uint32_t max_ua = SHENG_CT_FCC_DEFAULT_UA;
    if (sic_idx < 0) {
        st->sic_fcc_ua = SHENG_CT_FCC_DEFAULT_UA;
    } else {
        const ShengCtSicStep *step = &sic_table[sic_idx];
        min_ua = step->min_ma * 1000u;
        max_ua = step->max_ma * 1000u;
        if (step->ks == 0 && step->ki == 0 && step->kc == 0) {
            int64_t next = (int64_t)st->sic_fcc_ua;
            if (next < (int64_t)min_ua) next = (int64_t)min_ua;
            if (next > (int64_t)max_ua) next = (int64_t)max_ua;
            st->sic_fcc_ua = (uint32_t)next;
        } else {
            const int64_t ek   = (int64_t)step->target_mc - (int64_t)st->hist_mc[0];
            const int64_t ek_1 = (int64_t)step->target_mc - (int64_t)st->hist_mc[1];
            const int64_t ek_2 = (int64_t)step->target_mc - (int64_t)st->hist_mc[2];
            const int64_t delta = ((ek - ek_1) * (int64_t)step->ks +
                                   ek * (int64_t)step->ki +
                                   (ek - 2ll * ek_1 + ek_2) * (int64_t)step->kc) / 1000ll;
            int64_t next = (int64_t)st->sic_fcc_ua + delta;
            if (next < (int64_t)min_ua) next = (int64_t)min_ua;
            if (next > (int64_t)max_ua) next = (int64_t)max_ua;
            st->sic_fcc_ua = (uint32_t)next;
        }
    }

    /* Pack JEITA, USB-C NTC (60/55 C), and 50 W Qi wireless coil NTC (54/49 C) safety backstops. */
    st->jeita_tier = sheng_ct_update_jeita(st->jeita_tier, in->battery_mc);
    if (in->usb_valid) {
        if (in->usb_mc >= 60000) st->usb_hot = 1u;
        else if (in->usb_mc <= 55000) st->usb_hot = 0u;
    } else {
        st->usb_hot = 0u;
    }
    if (in->wls_valid) {
        if (in->wls_mc >= 54000) st->wls_hot = 1u;
        else if (in->wls_mc <= 49000) st->wls_hot = 0u;
    } else {
        st->wls_hot = 0u;
    }

    uint32_t eff_fcc = st->sic_fcc_ua;
    if (st->jeita_tier >= 3u) {
        if (eff_fcc > 300000u) eff_fcc = 300000u;
        if (st->profile == SHENG_CT_PROFILE_NORMAL && level < 15u) level = 15u;
    } else if (st->jeita_tier == 2u) {
        if (eff_fcc > 500000u) eff_fcc = 500000u;
        if (st->profile == SHENG_CT_PROFILE_NORMAL && level < 15u) level = 15u;
    } else if (st->jeita_tier == 1u) {
        if (eff_fcc > 1000000u) eff_fcc = 1000000u;
        if (st->profile == SHENG_CT_PROFILE_NORMAL && level < 14u) level = 14u;
    }
    if ((st->usb_hot || st->wls_hot) && eff_fcc > 1000000u) eff_fcc = 1000000u;

    if (level > max_lvl) level = max_lvl;
    if (eff_fcc < SHENG_CT_FCC_MIN_UA) eff_fcc = SHENG_CT_FCC_MIN_UA;
    if (eff_fcc > SHENG_CT_FCC_DEFAULT_UA) eff_fcc = SHENG_CT_FCC_DEFAULT_UA;

    const uint32_t q_fcc = sheng_ct_quantize_fcc(eff_fcc, SHENG_CT_FCC_MIN_UA, SHENG_CT_FCC_DEFAULT_UA);
    const uint32_t fcc_diff = q_fcc >= st->applied_fcc_ua ? (q_fcc - st->applied_fcc_ua) : (st->applied_fcc_ua - q_fcc);
    const int at_bound = (q_fcc == min_ua || q_fcc == max_ua ||
                          q_fcc == SHENG_CT_FCC_DEFAULT_UA || q_fcc == SHENG_CT_FCC_MIN_UA ||
                          st->jeita_tier != 0u || st->usb_hot != 0u || st->wls_hot != 0u);
    const int fcc_changed = (fcc_diff >= SHENG_CT_FCC_DEADBAND_UA) || (at_bound && q_fcc != st->applied_fcc_ua);
    const int lvl_changed = (uint8_t)level != st->applied_level;

    if (fcc_changed) st->applied_fcc_ua = q_fcc;
    if (lvl_changed) st->applied_level = (uint8_t)level;
    st->need_reset_send = 1u;

    out->virtual_mc = st->virtual_mc;
    out->profile = st->profile;
    out->sensor_fallback = st->sensor_fallback;
    out->jeita_tier = st->jeita_tier;
    out->usb_hot = st->usb_hot;
    out->wls_hot = st->wls_hot;
    out->thermal_level = st->applied_level;
    out->fcc_ua = st->applied_fcc_ua;
    out->write_due = (fcc_changed || lvl_changed) ? 1u : 0u;
}

#ifdef __cplusplus
}
#endif
#endif
