/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared refcounted SM8550 multimedia RPMh rail helper (mmcx.lvl, mxc.lvl, MM1) for
 * QcomIris (VideoProbe) and FuxiCamera. Pure-C refcount state machine is host-testable;
 * kernel implementation (FuxiMmRails.cpp) serializes APPS_RSC TCS 2 under AppsSmmuLock. */
#ifndef FUXI_MM_RAILS_H
#define FUXI_MM_RAILS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    FUXI_MM_CLIENT_CAMERA = 1u << 0,
    FUXI_MM_CLIENT_VIDEO  = 1u << 1,
    FUXI_MM_CLIENT_MASK   = FUXI_MM_CLIENT_CAMERA | FUXI_MM_CLIENT_VIDEO,
    FUXI_MM_RAIL_MMCX     = 1u << 0,
    FUXI_MM_RAIL_MXC      = 1u << 1,
    FUXI_MM_RAIL_MM1      = 1u << 2,
    FUXI_MM_RAIL_DISPLAY_RETAINED = FUXI_MM_RAIL_MMCX | FUXI_MM_RAIL_MXC,
    FUXI_MM_RAIL_ALL      = FUXI_MM_RAIL_MMCX | FUXI_MM_RAIL_MXC | FUXI_MM_RAIL_MM1
};

typedef struct FuxiMmRailState {
    uint32_t clients_mask;
    uint32_t active_mask;
    uint32_t on_count;
    uint32_t off_count;
    uint32_t errors;
} FuxiMmRailState;

static inline int fuxi_mm_client_bit_valid(uint32_t client_bit)
{
    return client_bit != 0u &&
           (client_bit & ~FUXI_MM_CLIENT_MASK) == 0u &&
           (client_bit & (client_bit - 1u)) == 0u;
}

/* Encode SM8550 BCM_TCS_CMD for fixed/enable-mask BCM (MM1):
 *   vote_y != 0 -> commit=1, valid=1, vote_y (e.g. 0x60000001u)
 *   vote_y == 0 -> commit=1, valid=0, vote_x=0, vote_y=0 (0x40000000u) */
static inline uint32_t fuxi_mm_rail_bcm_cmd(uint32_t vote_y)
{
    return (1u << 30) | (vote_y ? ((1u << 29) | (vote_y & 0x3fffu)) : 0u);
}

/* Plan a client get():
 *   returns -1 if client_bit is invalid
 *   returns  0 if no hardware RPMh transaction is needed (already held or rails already ON)
 *   returns  1 if hardware power-on (0 -> 1 transition) must be performed, then commit via
 *              fuxi_mm_rail_commit_get(st, client_bit, hw_ok) */
static inline int fuxi_mm_rail_plan_get(FuxiMmRailState *st, uint32_t client_bit)
{
    if (!st || !fuxi_mm_client_bit_valid(client_bit)) return -1;
    if ((st->clients_mask & client_bit) != 0u) return 0;
    if (st->clients_mask != 0u) {
        st->clients_mask |= client_bit;
        return 0;
    }
    return 1;
}

static inline void fuxi_mm_rail_commit_get(FuxiMmRailState *st, uint32_t client_bit, int hw_ok)
{
    if (!st || !fuxi_mm_client_bit_valid(client_bit)) return;
    if (hw_ok) {
        st->clients_mask |= client_bit;
        st->active_mask = FUXI_MM_RAIL_ALL;
        st->on_count++;
    } else {
        st->errors++;
    }
}

/* Plan a client put():
 *   returns -1 if client_bit is invalid
 *   returns  0 if no hardware RPMh transaction is needed (not held or another client still active)
 *   returns  1 if hardware MM1 gate-off (1 -> 0 transition) must be performed, then commit via
 *              fuxi_mm_rail_commit_put(st, client_bit, hw_ok)
 *   MMCX/MXC stay on (FUXI_MM_RAIL_DISPLAY_RETAINED) at the display's own level to keep MDSS/DSI0 alive. */
static inline int fuxi_mm_rail_plan_put(FuxiMmRailState *st, uint32_t client_bit)
{
    if (!st || !fuxi_mm_client_bit_valid(client_bit)) return -1;
    if ((st->clients_mask & client_bit) == 0u) return 0;
    const uint32_t next = st->clients_mask & ~client_bit;
    if (next != 0u) {
        st->clients_mask = next;
        return 0;
    }
    return 1;
}

static inline void fuxi_mm_rail_commit_put(FuxiMmRailState *st, uint32_t client_bit, int hw_ok)
{
    if (!st || !fuxi_mm_client_bit_valid(client_bit)) return;
    st->clients_mask &= ~client_bit;
    if (hw_ok) {
        st->active_mask = FUXI_MM_RAIL_DISPLAY_RETAINED;
        st->off_count++;
    } else {
        st->errors++;
    }
}

/* Levels of the shared rails (RPMH_REGULATOR_LEVEL_*) and what the display alone needs of them.
 * Rates per level are those of the vendor's dispcc-kalama.c: MDP clock 325 MHz at SVS, 375 at SVS_L1, 514 at NOM, and the
 * PLL behind it 1100 MHz at SVS, 1600 at SVS_L1. The panel's byte clock (below 187 MHz) needs less than SVS. */
enum {
    FUXI_MM_LEVEL_SVS    = 128u,
    FUXI_MM_LEVEL_SVS_L1 = 192u,
    FUXI_MM_LEVEL_NOM    = 256u
};

/* DISP_CC as it runs: the MDP clock's CMD and CFG registers and L and ALPHA of PLL0. */
typedef struct FuxiMmDispClock {
    uint32_t cmd, cfg, pll_l, pll_alpha;
} FuxiMmDispClock;

/* Rate of the PLL in kHz: 19.2 MHz * (L + ALPHA / 65536). */
static inline uint32_t fuxi_mm_disp_pll_khz(const FuxiMmDispClock *c)
{
    return (uint32_t)((19200ull * (((uint64_t)(c->pll_l & 0xffffu) << 16) + (c->pll_alpha & 0xffffu))) >> 16);
}

/* Rate of the MDP clock in kHz; 0 for a source other than PLL0, a pending change or no divider. */
static inline uint32_t fuxi_mm_disp_mdp_khz(const FuxiMmDispClock *c)
{
    const uint32_t hid = c->cfg & 0x1fu; /* 2 * divider - 1 */
    if ((c->cmd & 1u) != 0u || ((c->cfg >> 8) & 7u) != 1u || hid == 0u) return 0u;
    return (uint32_t)((uint64_t)fuxi_mm_disp_pll_khz(c) * 2u / (hid + 1u));
}

/* MMCX level for the display alone. NOM whenever the clock is not understood. */
static inline uint32_t fuxi_mm_display_level(const FuxiMmDispClock *c)
{
    const uint32_t mdp = fuxi_mm_disp_mdp_khz(c), pll = fuxi_mm_disp_pll_khz(c);
    if (mdp < 19200u) return FUXI_MM_LEVEL_NOM;
    if (mdp <= 325000u && pll <= 1100000u) return FUXI_MM_LEVEL_SVS;
    if (mdp <= 375000u && pll <= 1600000u) return FUXI_MM_LEVEL_SVS_L1;
    return FUXI_MM_LEVEL_NOM;
}

/* MXC level that goes with an MMCX level. Never below SVS_L1: the PLLs of the GPU's clock controller are on MXC too, and
 * SVS_L1 carries any of these PLLs up to 1600 MHz. */
static inline uint32_t fuxi_mm_mxc_level(uint32_t mmcx_level)
{
    return mmcx_level > FUXI_MM_LEVEL_SVS_L1 ? mmcx_level : FUXI_MM_LEVEL_SVS_L1;
}

/* A level set by hand for a measurement: one of the three, and not below the display's. */
static inline int fuxi_mm_test_level_valid(uint32_t level, uint32_t display_level)
{
    return (level == FUXI_MM_LEVEL_SVS || level == FUXI_MM_LEVEL_SVS_L1 || level == FUXI_MM_LEVEL_NOM) && level >= display_level;
}

/* Kernel API (implemented in FuxiMmRails.cpp, serialized under AppsSmmuLock). */
int fuxi_mm_rail_get(uint32_t client_bit);
void fuxi_mm_rail_put(uint32_t client_bit);
uint32_t fuxi_mm_rail_active_mask(void);
uint32_t fuxi_mm_rail_clients_mask(void);
/* kern.fuxi_mm_level: 0 = automatic, else the MMCX level for clients and idle alike. Returns an errno value. */
int fuxi_mm_rail_set_level(uint32_t level);
void fuxi_mm_rail_describe(char *text, unsigned size);

#ifdef __cplusplus
}
#endif

#endif /* FUXI_MM_RAILS_H */
