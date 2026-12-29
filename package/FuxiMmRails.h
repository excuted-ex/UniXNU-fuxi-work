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
 *   MMCX/MXC remain retained (FUXI_MM_RAIL_DISPLAY_RETAINED) to keep MDSS/DSI0 alive. */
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

/* Kernel API (implemented in FuxiMmRails.cpp). The functions may sleep; call them without sm8550_apps_smmu_lock held. */
int fuxi_mm_rail_get(uint32_t client_bit);
void fuxi_mm_rail_put(uint32_t client_bit);
uint32_t fuxi_mm_rail_active_mask(void);
uint32_t fuxi_mm_rail_clients_mask(void);

/* The camera's bandwidth on one of its three ports of the multimedia network, in bytes per second as the stock camera driver counts
 * it: HF the sum of the ISP paths (IFE, SFE), SF the sum of IPE, BPS and JPEG, ICP the firmware's own traffic. It holds until the
 * next call and is dropped by fuxi_mm_rail_put(FUXI_MM_CLIENT_CAMERA). 0, -EINVAL, -ENODEV without the camera's rail client, or
 * the error of the vote, which then stays at the previous value. */
enum { FUXI_CAMERA_PORT_HF, FUXI_CAMERA_PORT_SF, FUXI_CAMERA_PORT_ICP };
int fuxi_camera_set_bw(uint32_t port, uint64_t ab_bytes_per_s, uint64_t ib_bytes_per_s);
/* The video codec's bandwidth to the DDR and to the LLCC in kB/s, the sum over the running sessions, for as long as its rail client
 * is held. Same return values. */
int fuxi_video_set_bw(uint32_t ddr_kbps, uint32_t llcc_kbps);

#ifdef __cplusplus
}
#endif

#endif /* FUXI_MM_RAILS_H */
