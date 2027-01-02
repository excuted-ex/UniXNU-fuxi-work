/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure decision policy for the SM8550 Adreno 740 GPU DCVS governor.
 * Shared verbatim by GpuPowerProbe.cpp and host unit tests (tests/gpu_dcvs_policy_host.cpp). */
#ifndef SHENG_GPU_DCVS_POLICY_H
#define SHENG_GPU_DCVS_POLICY_H

#include <stdbool.h>
#include <stdint.h>

enum {
    SHENG_GPU_TOP = 8u,
    SHENG_GPU_SPAN_MAX = 8u,
    SHENG_GPU_THERMAL_GROUP_GPU = 4u,
    SHENG_GPU_THERMAL_NONE = (-2147483647 - 1),
    SHENG_GPU_PM_AUTO = 0u,
    SHENG_GPU_PM_LOW_POWER = 1u,
    SHENG_GPU_PM_HIGH_POWER = 2u,
    SHENG_GPU_DISPLAY_WAKE_OFF = 0u,
    SHENG_GPU_DISPLAY_WAKE_DESKTOP = 1u,
    SHENG_GPU_DISPLAY_WAKE_ALWAYS = 2u
};

/* Upstream Linux drivers/gpu/drm/msm/msm_gpu_devfreq.c (.polling_ms = 50):
 * a single sample >= 50 ms already covers a full devfreq evaluation window. */
#define SHENG_GPU_POLL_WINDOW_NS 50000000ull
/* Minimum GPU demand required before display_wake / wake_active boosts above idle floor:
 * prevents 0-3% busy background compositor/poster flips (e.g. ~1.5 ms @ 220 MHz) from
 * jumping to L7/L8 while preserving instant boost on genuine load or touch/scroll bursts. */
#define SHENG_GPU_DISPLAY_WAKE_BUSY_PM 80u
#define SHENG_GPU_DISPLAY_WAKE_JOB_NS 4000000ull

#ifdef __APPLE__
#define SHENG_GPU_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_GPU_RO_CONST
#endif

static const uint32_t sheng_gpu_mhz[SHENG_GPU_TOP + 1u] SHENG_GPU_RO_CONST = {0u, 220u, 295u, 348u, 401u, 475u, 550u, 615u, 680u};

typedef struct {
    unsigned floor;             /* Idle floor OPP index [1..SHENG_GPU_TOP], default 3 (348 MHz) */
    unsigned active_floor;      /* Active floor OPP index [floor..SHENG_GPU_TOP], default 6 (550 MHz) */
    unsigned max_level;         /* Software ceiling OPP index [floor..SHENG_GPU_TOP], default SHENG_GPU_TOP (8) */
    uint64_t idle_ns;           /* Quiet span before dropping to floor, default 400 ms */
    uint64_t display_bound_ns;  /* Max age of display fence wait to trigger L8 boost, default 250 ms */
    bool display_wake;          /* Enable display-wait early wake & boost */
    unsigned display_wake_mode; /* Tri-state policy: 0=off, 1=desktop-only (!active_gpu_render), 2=always */
    bool allow_boost;           /* Enable touch & wake boosts (false in LowPower / PanelOff) */
    bool cpuss_thermal_cap;     /* Legacy rollback: apply CPUSS thermal_level 1/2 caps (default false) */
    int32_t max_mc;             /* GPU cooldown threshold (millidegrees C), default 95000 (95 C) */
    int32_t hyst_mc;            /* Thermal ramp band below max_mc (millidegrees C), default 5000 (5 C -> 90..95 C) */
    unsigned thermal_floor;     /* Lowest OPP thermal cooldown may drop to [1..floor] */
    unsigned touch_level;       /* Lowest OPP under a touch and while active, 0 = max_level and active_floor */
} ShengGpuDcvsConfig;

typedef struct {
    unsigned cur;
    unsigned hold;
    unsigned span_active;
    bool active;
    bool busy_active;
    uint64_t sum_busy;
    uint64_t sum_ns;
    uint64_t need_mhz;
    uint64_t peak_mhz;
    uint64_t run_ns;
    uint64_t quiet_ns;
    uint64_t disp_age_ns;
    bool touch_active;
    bool wake_active;
    int32_t gpu_mc;
    unsigned stock_want;        /* level of the Linux governor (ShengGpuDevfreq), 0 = the load rules below decide */
    uint32_t boost_mhz;         /* with stock_want: lowest frequency while a boost holds (msm_devfreq_boost), 0 without one */
} ShengGpuDcvsInput;

/* msm_gpu_devfreq.c of Linux with devfreq's simple_ondemand: every 50 ms the highest frequency above 50 % load, the present one above
 * 40 %, otherwise the one that gives 45 %. */
typedef struct {
    uint64_t busy_ns, ns;
} ShengGpuDevfreq;

typedef struct {
    unsigned down;
    bool cooling;
    uint8_t warm_cap;
} ShengGpuDcvsState;

typedef struct {
    unsigned want;
    unsigned reason;
    bool rested;
    bool display_boosted;
    bool warm_capped;
    bool cooling_sample;
} ShengGpuDcvsDecision;

static inline unsigned sheng_gpu_level_for(uint64_t mhz)
{
    unsigned l = 1u;
    while (l < SHENG_GPU_TOP && sheng_gpu_mhz[l] < mhz) ++l;
    return l;
}

/* The governor of the stock software, msm-adreno-tz (kgsl governor_msm_adreno_tz.c, kgsl_pwrscale.c, adreno_gen7_gmu.c): the driver sums
 * the time and the GPU's busy time, and the secure world of the phone answers how many power levels to go. It is asked while work goes
 * on, at most every 10 ms, once the sums reach 5 ms and 1 ms busy; more than 50 ms busy since the last answer selects the highest
 * level without asking. After 80 ms without work the GPU goes to the lowest level (qcom,initial-pwrlevel) and the sums start anew.
 * Level 0 is the highest here. */
#define SHENG_GPU_TZ_INTERVAL_NS 10000000ull    /* KGSL_GOVERNOR_CALL_INTERVAL */
#define SHENG_GPU_TZ_IDLE_NS 80000000ull        /* CONFIG_QCOM_KGSL_IDLE_TIMEOUT */
enum { SHENG_GPU_TZ_FLOOR_US = 5000, SHENG_GPU_TZ_MIN_BUSY_US = 1000, SHENG_GPU_TZ_CEILING_US = 50000 };
typedef struct {
    uint64_t total_us, busy_us; /* since the last answer */
    uint64_t ns, busy_ns;       /* since the last call */
    bool asleep;
} ShengGpuTz;

/* A window of `ns` with `busy_ns` of work. Returns whether the secure world is to be asked; `steps` holds the answer when it is not. */
static inline bool sheng_gpu_tz_sample(ShengGpuTz *tz, unsigned cur, bool active, uint64_t quiet_ns, uint64_t ns, uint64_t busy_ns, int *steps)
{
    *steps = 0;
    if (tz->asleep) {
        if (!active) return false;
        tz->asleep = false;     /* kgsl_pwrscale_wake: the time before does not count */
        return false;
    }
    if (!active && quiet_ns >= SHENG_GPU_TZ_IDLE_NS) {
        tz->total_us = tz->busy_us = tz->ns = tz->busy_ns = 0u;
        tz->asleep = true;
        *steps = (int)(cur - 1u);
        return false;
    }
    tz->ns += ns;
    tz->busy_ns += busy_ns;
    if (!active || tz->ns < SHENG_GPU_TZ_INTERVAL_NS) return false;
    tz->total_us += tz->ns / 1000u;
    tz->busy_us += tz->busy_ns / 1000u;
    tz->ns = tz->busy_ns = 0u;
    if (tz->total_us < SHENG_GPU_TZ_FLOOR_US || tz->busy_us < SHENG_GPU_TZ_MIN_BUSY_US) return false;
    if (tz->busy_us > SHENG_GPU_TZ_CEILING_US) {
        *steps = -(int)(SHENG_GPU_TOP - cur);
        tz->total_us = tz->busy_us = 0u;
        return false;
    }
    return true;
}

/* The level `steps` power levels below `cur` (negative: above). */
static inline unsigned sheng_gpu_tz_level(unsigned cur, int steps)
{
    const int level = (int)cur - steps;
    return level < 1 ? 1u : level > (int)SHENG_GPU_TOP ? (unsigned)SHENG_GPU_TOP : (unsigned)level;
}

static inline ShengGpuDcvsConfig sheng_gpu_dcvs_make_config(
    unsigned floor,
    unsigned active_floor,
    unsigned idle_ms,
    bool display_wake,
    unsigned max_c,
    unsigned hyst_c)
{
    ShengGpuDcvsConfig cfg;
    cfg.touch_level = 0u;
    if (floor < 1u) floor = 1u;
    if (floor > SHENG_GPU_TOP) floor = SHENG_GPU_TOP;
    if (active_floor < floor) active_floor = floor;
    if (active_floor > SHENG_GPU_TOP) active_floor = SHENG_GPU_TOP;
    if (idle_ms < 80u) idle_ms = 80u;
    if (idle_ms > 5000u) idle_ms = 5000u;
    if (max_c < 70u) max_c = 70u;
    if (max_c > 105u) max_c = 105u;
    if (hyst_c < 2u) hyst_c = 2u;
    if (hyst_c >= max_c - 50u) hyst_c = 5u;
    cfg.floor = floor;
    cfg.active_floor = active_floor;
    cfg.max_level = SHENG_GPU_TOP;
    cfg.idle_ns = (uint64_t)idle_ms * 1000000ull;
    cfg.display_bound_ns = 250000000ull;
    cfg.display_wake = display_wake;
    cfg.display_wake_mode = display_wake ? SHENG_GPU_DISPLAY_WAKE_ALWAYS : SHENG_GPU_DISPLAY_WAKE_OFF;
    cfg.allow_boost = true;
    cfg.cpuss_thermal_cap = false;
    cfg.max_mc = (int32_t)max_c * 1000;
    cfg.hyst_mc = (int32_t)hyst_c * 1000;
    cfg.thermal_floor = floor;
    return cfg;
}

static inline void sheng_gpu_dcvs_set_display_wake_mode(ShengGpuDcvsConfig *cfg, unsigned mode)
{
    if (!cfg) return;
    if (mode > SHENG_GPU_DISPLAY_WAKE_ALWAYS) mode = SHENG_GPU_DISPLAY_WAKE_ALWAYS;
    cfg->display_wake_mode = mode;
    cfg->display_wake = (mode != SHENG_GPU_DISPLAY_WAKE_OFF);
}

/* Default gpu-dcvs-display-wake mode:
 * - macOS (XNU_TARGET_OS_OSX): DESKTOP (1) suppresses display_wake during non-WindowServer 3D apps.
 * - iOS (!XNU_TARGET_OS_OSX): ALWAYS (2) because SpringBoard, MobileSafari, and WebKit.GPU submit
 *   Metal directly (isRenderServer() only excludes backboardd), so DESKTOP mode would suppress
 *   display_wake during interactive UI/browser frames. */
static inline unsigned sheng_gpu_dcvs_default_display_wake_mode(bool is_osx)
{
    return is_osx ? SHENG_GPU_DISPLAY_WAKE_DESKTOP : SHENG_GPU_DISPLAY_WAKE_ALWAYS;
}

typedef struct {
    uint64_t busy[SHENG_GPU_SPAN_MAX];
    uint64_t ns[SHENG_GPU_SPAN_MAX];
    uint64_t work[SHENG_GPU_SPAN_MAX];
    unsigned span;
    unsigned at;
    unsigned active_mask;
} ShengGpuDcvsSpan;

typedef struct {
    uint64_t sum_busy;
    uint64_t sum_ns;
    uint64_t sum_work;
    uint64_t need_mhz;
    uint32_t busy_pm;
    unsigned span_active;
} ShengGpuDcvsSpanSample;

static inline void sheng_gpu_dcvs_span_reset(ShengGpuDcvsSpan *s)
{
    if (!s) return;
    for (unsigned i = 0u; i < SHENG_GPU_SPAN_MAX; ++i) {
        s->busy[i] = 0ull;
        s->ns[i] = 0ull;
        s->work[i] = 0ull;
    }
    s->at = 0u;
    s->active_mask = 0u;
}

static inline void sheng_gpu_dcvs_span_init(ShengGpuDcvsSpan *s, unsigned span)
{
    if (!s) return;
    if (span < 1u) span = 1u;
    if (span > SHENG_GPU_SPAN_MAX) span = SHENG_GPU_SPAN_MAX;
    s->span = span;
    sheng_gpu_dcvs_span_reset(s);
}

/* Record one GPU busy sample into the rolling span window (msm_gpu_devfreq .polling_ms = 50 parity).
 * When a single sample already spans >= 50 ms (e.g. 100 ms idle-floor poll), clear prior stale slots
 * and active_mask before recording so a burst is judged directly against the 50% busy formula
 * (need = sum_work * 2 / sum_ns) instead of being diluted 3x-7x across prior 100 ms idle sleeps.
 * Likewise, clear any prior >= 50 ms slow-poll slot when resuming fast (< 50 ms) polling. */
static inline ShengGpuDcvsSpanSample sheng_gpu_dcvs_span_record(
    ShengGpuDcvsSpan *s,
    uint64_t busy_ns,
    uint64_t ns,
    uint32_t cur_mhz,
    bool active)
{
    ShengGpuDcvsSpanSample out = {0ull, 0ull, 0ull, 0ull, 0u, 0u};
    if (!s || !ns) return out;
    unsigned span = s->span;
    if (span < 1u) span = 1u;
    if (span > SHENG_GPU_SPAN_MAX) span = SHENG_GPU_SPAN_MAX;
    s->span = span;
    if (busy_ns > ns) busy_ns = ns;

    bool clear_prior = (ns >= SHENG_GPU_POLL_WINDOW_NS);
    if (!clear_prior) {
        for (unsigned i = 0u; i < span; ++i) {
            if (s->ns[i] >= SHENG_GPU_POLL_WINDOW_NS) {
                clear_prior = true;
                break;
            }
        }
    }
    if (clear_prior) sheng_gpu_dcvs_span_reset(s);

    s->busy[s->at] = busy_ns;
    s->ns[s->at] = ns;
    s->work[s->at] = busy_ns * (uint64_t)cur_mhz;
    s->at = (s->at + 1u) % span;
    s->active_mask = ((s->active_mask << 1) | (active ? 1u : 0u)) & ((1u << span) - 1u);

    for (unsigned i = 0u; i < span; ++i) {
        out.sum_busy += s->busy[i];
        out.sum_ns += s->ns[i];
        out.sum_work += s->work[i];
    }
    out.span_active = s->active_mask;
    if (out.sum_ns) {
        out.busy_pm = (uint32_t)(out.sum_busy * 1000ull / out.sum_ns);
        out.need_mhz = (out.sum_work * 2ull) / out.sum_ns;
    }
    return out;
}

static inline void sheng_gpu_dcvs_set_cpuss_thermal_cap(ShengGpuDcvsConfig *cfg, bool enabled)
{
    if (!cfg) return;
    cfg->cpuss_thermal_cap = enabled;
}

/* Compute runtime effective DCVS config from boot defaults, power mode, panel-off state,
 * multi-source thermal pressure level (0=Nominal, 1=Moderate, 2=Heavy, 3=Trapping, 4=Sleeping),
 * and active non-WindowServer GPU renderer state (desktop-only display_wake suppression during gaming).
 * Always allows thermal cooldown down to L1 (220 MHz / 2.14 GB/s). */
static inline ShengGpuDcvsConfig sheng_gpu_dcvs_effective_config_ex(
    const ShengGpuDcvsConfig *base,
    uint32_t power_mode,
    bool panel_off,
    uint32_t thermal_level,
    bool active_gpu_render)
{
    ShengGpuDcvsConfig cfg = *base;
    if (cfg.max_level < 1u || cfg.max_level > SHENG_GPU_TOP) cfg.max_level = SHENG_GPU_TOP;
    cfg.thermal_floor = 1u;

    if (cfg.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_OFF) {
        cfg.display_wake = false;
    } else if (cfg.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_DESKTOP) {
        cfg.display_wake = (!active_gpu_render && thermal_level == 0u &&
                            power_mode == SHENG_GPU_PM_AUTO && !panel_off);
    } else {
        cfg.display_wake = true;
    }

    if (power_mode == SHENG_GPU_PM_LOW_POWER) {
        cfg.floor = 1u;
        if (cfg.active_floor > 3u) cfg.active_floor = 3u;
        if (cfg.max_level > 5u) cfg.max_level = 5u;
        cfg.display_wake = false;
        cfg.allow_boost = false;
        if (cfg.idle_ns > 200000000ull) cfg.idle_ns = 200000000ull;
    }

    if (panel_off) {
        cfg.floor = 1u;
        cfg.active_floor = 1u;
        if (cfg.max_level > 3u) cfg.max_level = 3u;
        cfg.display_wake = false;
        cfg.allow_boost = false;
        cfg.idle_ns = 80000000ull;
    }

    if (thermal_level >= 1u) {
        cfg.display_wake = false;
        if (thermal_level >= 3u) {
            cfg.floor = 1u;
            cfg.active_floor = 1u;
            if (thermal_level == 3u) {
                if (cfg.max_level > 2u) cfg.max_level = 2u;
            } else {
                cfg.max_level = 1u;
            }
            cfg.allow_boost = false;
        } else if (cfg.cpuss_thermal_cap) {
            /* Legacy rollback (gpu-dcvs-cpuss-cap=1): clamp GPU max_level on CPUSS Moderate/Heavy.
             * By default (cpuss_thermal_cap=false), thermal_level <= 2 leaves Adreno 740 governed by
             * its own GPU-die thermal curve (90.5..94.5 C ramp, >= 95 C cooldown to L1). */
            if (thermal_level == 1u) {
                if (cfg.max_level > 6u) cfg.max_level = 6u;
            } else {
                cfg.floor = 1u;
                if (cfg.active_floor > 3u) cfg.active_floor = 3u;
                if (cfg.max_level > 4u) cfg.max_level = 4u;
                cfg.allow_boost = false;
            }
        }
    }

    if (cfg.floor < 1u) cfg.floor = 1u;
    if (cfg.floor > SHENG_GPU_TOP) cfg.floor = SHENG_GPU_TOP;
    if (cfg.max_level < cfg.floor) cfg.max_level = cfg.floor;
    if (cfg.active_floor < cfg.floor) cfg.active_floor = cfg.floor;
    if (cfg.active_floor > cfg.max_level) cfg.active_floor = cfg.max_level;
    if (cfg.thermal_floor < 1u) cfg.thermal_floor = 1u;
    if (cfg.thermal_floor > cfg.floor) cfg.thermal_floor = cfg.floor;
    return cfg;
}

static inline ShengGpuDcvsConfig sheng_gpu_dcvs_effective_config(
    const ShengGpuDcvsConfig *base,
    uint32_t power_mode,
    bool panel_off,
    uint32_t thermal_level)
{
    return sheng_gpu_dcvs_effective_config_ex(base, power_mode, panel_off, thermal_level, false);
}

/* Wave B1 bright-screen desktop idle floor: allows quiet bright desktops to rest at L1 (220 MHz)
 * instead of L3 (348 MHz) when no non-WindowServer GPU renderer is active, keeping active_floor/boosts intact. */
static inline void sheng_gpu_dcvs_apply_bright_save(
    ShengGpuDcvsConfig *cfg,
    uint32_t power_mode,
    bool panel_off,
    bool active_gpu_render,
    bool bright_save)
{
    if (!cfg || !bright_save || panel_off || active_gpu_render || power_mode != SHENG_GPU_PM_AUTO) return;
    if (cfg->floor > 1u) cfg->floor = 1u;
    if (cfg->thermal_floor > cfg->floor) cfg->thermal_floor = cfg->floor;
}

static inline unsigned sheng_gpu_dcvs_poll_ms(bool panel_off, bool idle_at_floor, bool trace_perf)
{
    if (panel_off) return idle_at_floor ? 250u : 100u;
    if (trace_perf) return 16u;
    // Panel on: sample the floor every 8 ms as well. A 100 ms floor sleep let
    // idle->burst GPU work (app launches, video start, post-touch animations)
    // run tens of ms at 220 MHz before the first busy sample raised the vote.
    return idle_at_floor ? 8u : 16u;
}

static inline bool sheng_gpu_dcvs_eligible(const ShengGpuDcvsConfig *cfg, bool cooling, int32_t gpu_mc, unsigned cur)
{
    const unsigned top = (cfg->max_level >= 1u && cfg->max_level <= SHENG_GPU_TOP) ? cfg->max_level : SHENG_GPU_TOP;
    const int32_t resume_mc = cfg->max_mc - cfg->hyst_mc;
    return cfg->display_wake && !cooling && (gpu_mc == SHENG_GPU_THERMAL_NONE || gpu_mc < resume_mc) && cur < top;
}

static inline unsigned sheng_gpu_devfreq_update(ShengGpuDevfreq *d, unsigned cur, uint64_t ns, uint64_t busy_ns)
{
    d->ns += ns;
    d->busy_ns += busy_ns;
    if (d->ns < SHENG_GPU_POLL_WINDOW_NS) return cur;
    const uint64_t busy = d->busy_ns / 1000ull, total = d->ns / 1000ull;
    d->busy_ns = d->ns = 0ull;
    if (busy * 100ull > total * 50ull) return SHENG_GPU_TOP;
    if (busy * 100ull > total * 40ull) return cur;
    return sheng_gpu_level_for((busy * sheng_gpu_mhz[cur] * 100ull + total * 45ull - 1ull) / (total * 45ull));
}

static inline ShengGpuDcvsDecision sheng_gpu_dcvs_decide(
    const ShengGpuDcvsConfig *cfg,
    const ShengGpuDcvsInput *in,
    ShengGpuDcvsState *st)
{
    ShengGpuDcvsDecision out = {in->cur, 0u, false, false, false, false};
    const unsigned top = (cfg->max_level >= 1u && cfg->max_level <= SHENG_GPU_TOP) ? cfg->max_level : SHENG_GPU_TOP;
    const unsigned tfloor = (cfg->thermal_floor >= 1u && cfg->thermal_floor <= cfg->floor) ? cfg->thermal_floor : cfg->floor;
    const bool demand_for_wake = in->touch_active ||
        (in->sum_ns > 0ull && in->sum_busy * 1000ull >= in->sum_ns * SHENG_GPU_DISPLAY_WAKE_BUSY_PM) ||
        in->sum_busy >= SHENG_GPU_DISPLAY_WAKE_JOB_NS;
    /* A touch_level leaves the frames of the UI to the load as well. */
    const bool display_bound = cfg->display_wake && !cfg->touch_level && in->active && demand_for_wake &&
        in->disp_age_ns <= cfg->display_bound_ns;

    if (in->stock_want) {
        out.want = in->stock_want < top ? in->stock_want : top;
        out.reason = 2u;
    } else if (in->sum_busy * 100ull >= in->sum_ns * 85ull || in->run_ns >= 50000000ull || display_bound) {
        if (display_bound && in->sum_busy * 100ull < in->sum_ns * 85ull && in->cur < top)
            out.display_boosted = true;
        out.want = top;
        out.reason = 1u;
    } else if (sheng_gpu_level_for(in->need_mhz * 11ull / 10ull) > in->cur) {
        out.want = sheng_gpu_level_for(in->need_mhz * 11ull / 10ull);
        if (out.want > top) out.want = top;
        out.reason = 2u;
    } else if (in->span_active) {
        unsigned min_active = in->busy_active ? cfg->active_floor : cfg->floor;
        if (cfg->touch_level >= cfg->floor && cfg->touch_level < min_active) min_active = cfg->touch_level;
        if (in->cur < min_active) {
            out.want = min_active;
            out.reason = 7u;
        } else if (in->cur > min_active && in->peak_mhz * 10ull <= (uint64_t)sheng_gpu_mhz[in->cur - 1u] * 8ull) {
            if (++st->down >= 4u + in->hold) {
                out.want = in->cur - 1u;
                out.reason = 3u;
            }
        } else {
            st->down = 0u;
        }
    } else {
        if (in->quiet_ns >= cfg->idle_ns) {
            out.want = cfg->floor;
            out.reason = 4u;
            out.rested = true;
        }
    }

    if (in->stock_want) {
        /* A late frame, and work after a pause: twice the frequency for one interval. No boost for a touch. */
        unsigned boost = in->boost_mhz ? sheng_gpu_level_for(in->boost_mhz) : 0u;
        if (boost > top) boost = top;
        if (cfg->allow_boost && out.want < boost) {
            out.want = boost;
            out.reason = 6u;
        }
    } else if (cfg->allow_boost && in->touch_active) {
        /* touch_level 1..top is a floor under a touch and the load decides above it; 0 holds the top level. */
        const unsigned touch = cfg->touch_level >= 1u && cfg->touch_level < top ? cfg->touch_level : top;
        if (out.want < touch || touch == top) {
            out.want = touch;
            out.reason = 5u;
        }
    } else if (cfg->allow_boost && in->wake_active && demand_for_wake) {
        const uint64_t wake_mhz = (uint64_t)sheng_gpu_mhz[in->cur] * 2ull > 578ull ? (uint64_t)sheng_gpu_mhz[in->cur] * 2ull : 578ull;
        unsigned wake = sheng_gpu_level_for(wake_mhz);
        if (wake > top) wake = top;
        if (out.want < wake) {
            out.want = wake;
            out.reason = 6u;
        }
    }
    if (out.want > top) {
        out.want = top;
        out.reason = 3u;
    }
    if (out.want < cfg->floor) {
        out.want = cfg->floor;
        out.reason = 7u;
    }

    /* Smooth thermal headroom envelope using ThermalProbe GPU TSENS:
     * default max_mc=95 C, hyst_mc=5 C (resume_mc=90 C, 15 C below SM8550 110 C critical trip, avoiding throttling during
     * normal 86-89 C gaming equilibrium). Full top level through 90.6 C, smooth nearest-step easing across 90.7..94.9 C down to
     * warm_floor (L4 = 401 MHz when top >= 4, preventing steep mid-band drops), hard cooldown >= 95 C down to thermal_floor
     * (L1 = 220 MHz / 2.14 GB/s under runtime effective config) until <= 90 C. */
    const int32_t resume_mc = cfg->max_mc - cfg->hyst_mc;
    if (in->gpu_mc != SHENG_GPU_THERMAL_NONE) {
        if (in->gpu_mc >= cfg->max_mc) {
            st->cooling = true;
            st->warm_cap = 0u;
        } else if (in->gpu_mc <= resume_mc) {
            st->cooling = false;
            st->warm_cap = 0u;
        }
        if (st->cooling) {
            if (out.want > tfloor) {
                out.want = tfloor;
                out.reason = 3u;
            }
            out.cooling_sample = true;
        } else if (in->gpu_mc > resume_mc) {
            const unsigned warm_floor = (top >= 4u && tfloor < 4u) ? 4u : tfloor;
            const uint32_t headroom = (uint32_t)(cfg->max_mc - in->gpu_mc);
            const uint32_t span_levels = top > warm_floor ? (uint32_t)(top - warm_floor) : 0u;
            const uint32_t step = (span_levels * headroom + (uint32_t)cfg->hyst_mc / 2u) / (uint32_t)cfg->hyst_mc;
            unsigned limit = warm_floor + (unsigned)step;
            if (limit > top) limit = top;
            /* Match SM8550 DTS 1 C hysteresis before relaxing an active intermediate warm cap. */
            if (st->warm_cap != 0u && limit > st->warm_cap) {
                const int32_t hyst_mc = in->gpu_mc + 1000;
                if (hyst_mc >= cfg->max_mc) {
                    limit = st->warm_cap;
                } else {
                    const uint32_t h_head = (uint32_t)(cfg->max_mc - hyst_mc);
                    const uint32_t h_step = (span_levels * h_head + (uint32_t)cfg->hyst_mc / 2u) / (uint32_t)cfg->hyst_mc;
                    const unsigned h_limit = warm_floor + (unsigned)h_step;
                    if (h_limit <= st->warm_cap) limit = st->warm_cap;
                }
            }
            st->warm_cap = limit < top ? (uint8_t)limit : 0u;
            if (out.want > limit) {
                out.want = limit;
                out.reason = 3u;
                out.warm_capped = true;
            }
        }
    } else {
        st->cooling = false;
        st->warm_cap = 0u;
    }
    return out;
}

#endif /* SHENG_GPU_DCVS_POLICY_H */
