/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan+UBSan unit test for SM8550/A740 GpuIfpc.h fail-closed MMIO & restart gates. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "GpuIfpc.h"

struct mock_gpu {
    uint32_t gx_status;
    uint32_t ahb_status;
    uint32_t fence_ctrl;
    uint32_t keepalive;
    uint32_t gpu_reg_val;
    int oob_wake_ok;
    int oob_skip_set;
    int oob_held;
    int wake_on_drop_edge;
    int recollapse_without_oob;
    unsigned oob_acquires;
    unsigned oob_releases;
    unsigned oob_release_calls;
    unsigned ahb_clears;
    uint32_t last_ahb_clear_mask;
    unsigned clear_while_fenced;
    unsigned fence_open_after_polls;
    unsigned fence_polls;
    unsigned gpu_reads;
    unsigned gpu_writes;
    unsigned gpu_writes_landed;
    unsigned keepalive_ons;
    unsigned keepalive_offs;
    unsigned seq;
    unsigned oob_acquire_seq;
    unsigned gx_read_seq;
    unsigned gx_write_land_seq;
    unsigned oob_release_seq;
    unsigned hw_oob_sets;
    unsigned hw_oob_clears;
    int hw_oob_on;
    int hw_oob_fail;
};

static int mock_hw_set_oob(void *cookie) {
    struct mock_gpu *m = (struct mock_gpu *)cookie;
    m->hw_oob_sets++;
    if (m->hw_oob_fail) return -2;
    m->hw_oob_on = 1;
    m->gx_status = 0u;
    m->fence_ctrl = 0u;
    return 0;
}

static void mock_hw_clear_oob(void *cookie) {
    struct mock_gpu *m = (struct mock_gpu *)cookie;
    m->hw_oob_clears++;
    m->hw_oob_on = 0;
}

static sheng_gpu_ifpc_state_t *g_ref_state = NULL;
static struct mock_gpu *g_ref_mock = NULL;

static int ref_oob_acquire(void *cookie, int *did_set_oob) {
    (void)cookie;
    return sheng_gpu_ifpc_oob_acquire_locked(
        g_ref_state, mock_hw_set_oob, mock_hw_clear_oob, g_ref_mock, did_set_oob);
}

static void ref_oob_release(void *cookie, int did_set_oob) {
    (void)cookie;
    if (!did_set_oob) return;
    sheng_gpu_ifpc_oob_release_locked(g_ref_state, mock_hw_clear_oob, g_ref_mock);
}

static int mock_read_gmu(void *cookie, uint32_t reg, uint32_t *out) {
    struct mock_gpu *m = (struct mock_gpu *)cookie;
    if (reg == SHENG_GMU_REG_GX_STATUS) *out = m->gx_status;
    else if (reg == SHENG_GMU_REG_AHB_FENCE_STATUS) *out = m->ahb_status;
    else if (reg == SHENG_GMU_REG_AO_AHB_FENCE_CTRL) {
        if (m->recollapse_without_oob && !m->oob_held && m->fence_ctrl != 0u) {
            /* Simulates GX waking momentarily so poll sees fence_ctrl==0 && gx==0,
             * then re-collapsing via 300 us IFPC hysteresis on the retry write. */
            m->fence_ctrl = 0u;
            m->gx_status = 0u;
        }
        if (m->fence_open_after_polls > 0u) {
            m->fence_polls++;
            if (m->fence_polls >= m->fence_open_after_polls) {
                m->fence_ctrl = 0u;
                m->gx_status = 0u;
            }
        }
        *out = m->fence_ctrl;
    } else *out = 0u;
    return 0;
}

static int mock_write_gmu(void *cookie, uint32_t reg, uint32_t val) {
    struct mock_gpu *m = (struct mock_gpu *)cookie;
    if (reg == SHENG_GMU_REG_KEEPALIVE) {
        m->keepalive = val;
        if (val) m->keepalive_ons++;
        else m->keepalive_offs++;
    } else if (reg == SHENG_GMU_REG_AHB_FENCE_STATUS_CLR) {
        if (m->fence_ctrl != 0u) m->clear_while_fenced++;
        m->last_ahb_clear_mask = val;
        m->ahb_status &= ~val;
        m->ahb_clears++;
    }
    return 0;
}

static int mock_read_gpu(void *cookie, uint32_t reg, uint32_t *out) {
    struct mock_gpu *m = (struct mock_gpu *)cookie;
    (void)reg;
    m->gpu_reads++;
    m->gx_read_seq = ++m->seq;
    *out = m->gpu_reg_val;
    return 0;
}

static int mock_write_gpu(void *cookie, uint32_t reg, uint32_t val) {
    struct mock_gpu *m = (struct mock_gpu *)cookie;
    const uint32_t drop_bit = (reg >= 0x8a0u && reg <= 0x8d2u) ? 0x2u : 0x1u;
    m->gpu_writes++;
    if (m->recollapse_without_oob && !m->oob_held) {
        /* 300 us IFPC hysteresis re-collapses GX right as the lockless write hits AHB. */
        m->fence_ctrl = 1u;
        m->gx_status = 0x3u;
        m->ahb_status |= drop_bit;
        return 0;
    }
    if (m->fence_ctrl != 0u) {
        const int had_drop = (m->ahb_status & drop_bit) != 0u;
        m->ahb_status |= drop_bit;
        if (m->wake_on_drop_edge && !had_drop && m->fence_open_after_polls == 0u) {
            /* Fresh 0->1 edge on WRITEDROPPED wakes GMU after 20 polls (~200 us). */
            m->fence_polls = 0u;
            m->fence_open_after_polls = 20u;
        }
        return 0;
    }
    m->gpu_writes_landed++;
    m->gx_write_land_seq = ++m->seq;
    m->gpu_reg_val = val;
    return 0;
}

static void mock_barrier(void *cookie) { (void)cookie; }
static void mock_delay_us(void *cookie, unsigned us) { (void)cookie; (void)us; }

static int mock_oob_acquire(void *cookie, int *did_set_oob) {
    struct mock_gpu *m = (struct mock_gpu *)cookie;
    m->oob_acquires++;
    m->oob_acquire_seq = ++m->seq;
    if (!m->oob_wake_ok) {
        if (did_set_oob) *did_set_oob = 0;
        return -2;
    }
    m->gx_status = 0u;
    m->fence_ctrl = 0u;
    m->oob_held = 1;
    if (did_set_oob) *did_set_oob = m->oob_skip_set ? 0 : 1;
    return 0;
}

static void mock_oob_release(void *cookie, int did_set_oob) {
    struct mock_gpu *m = (struct mock_gpu *)cookie;
    m->oob_release_calls++;
    m->oob_held = 0;
    if (did_set_oob) {
        m->oob_releases++;
        m->oob_release_seq = ++m->seq;
    }
}

int main(void) {
    const struct sheng_gpu_ifpc_ops base_ops = {
        .read_gmu = mock_read_gmu,
        .read_gpu = mock_read_gpu,
        .write_gpu = mock_write_gpu,
        .barrier = mock_barrier,
        .delay_us = mock_delay_us,
    };
    const struct sheng_gpu_ifpc_guard_ops guard_ops = {
        .base = &base_ops,
        .write_gmu = mock_write_gmu,
        .irq_disable = NULL,
        .irq_restore = NULL,
        .oob_acquire = mock_oob_acquire,
        .oob_release = mock_oob_release,
    };

    /* 1. Sticky historical drop bits (0x3 in 0x23b13) while GX is live & unfenced MUST NOT poison fenced_read,
     *    AND thread-context fenced_read MUST STILL acquire ACKed OOB_GPU_SET strictly BEFORE reading GX
     *    (prevents fx_t14 GMU GX-collapse-mid-read GPU_NOC bus hang -> TZ FIQ hard reset). */
    {
        struct mock_gpu m = {
            .gx_status = 0u,
            .ahb_status = 0x3u,
            .fence_ctrl = 0u,
            .gpu_reg_val = 0x12345678u,
            .oob_wake_ok = 1,
        };
        sheng_gpu_ifpc_keepalive_t ka = {0};
        uint32_t out = 0u;
        assert(sheng_gpu_ifpc_fenced_read(&guard_ops, &m, &ka, 0x0210u * 4u, &out) == 0);
        assert(out == 0x12345678u);
        assert(m.gpu_reads == 1u);
        assert(m.oob_acquires == 1u && m.oob_releases == 1u);
        assert(m.oob_acquire_seq > 0u && m.oob_acquire_seq < m.gx_read_seq && m.gx_read_seq < m.oob_release_seq);
        assert(m.keepalive == 0u && m.keepalive_ons == 1u && m.keepalive_offs == 1u);
        assert(sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
    }

    /* 1b. Even if gx_status momentarily reads 0, OOB_GPU_SET failure MUST fail closed with ZERO GX reads! */
    {
        struct mock_gpu m = {
            .gx_status = 0u,
            .ahb_status = 0u,
            .fence_ctrl = 0u,
            .gpu_reg_val = 0x55aa55aau,
            .oob_wake_ok = 0,
        };
        sheng_gpu_ifpc_keepalive_t ka = {0};
        uint32_t out = 0xdeadbeefu;
        assert(sheng_gpu_ifpc_fenced_read(&guard_ops, &m, &ka, 0x08a0u, &out) < 0);
        assert(out == 0u && m.gpu_reads == 0u);
        assert(m.oob_acquires == 1u && m.oob_releases == 0u);
        assert(m.keepalive == 0u && m.keepalive_ons == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
    }

    /* 2. Collapsed GX (0x3) with sticky 0x23b13 -> wakes via OOB_GPU_SET WITHOUT clearing 0x23b14=0x7, reads GX, releases OOB+KA. */
    {
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x3u,
            .fence_ctrl = 0x1u,
            .gpu_reg_val = 0xfeedbeefu,
            .oob_wake_ok = 1,
        };
        sheng_gpu_ifpc_keepalive_t ka = {0};
        uint32_t out = 0u;
        assert(sheng_gpu_ifpc_fenced_read(&guard_ops, &m, &ka, 0x0210u * 4u, &out) == 0);
        assert(out == 0xfeedbeefu);
        assert(m.oob_acquires == 1u && m.oob_releases == 1u);
        assert(m.ahb_clears == 0u && m.ahb_status == 0x3u); /* never clobber concurrent WPTR/preempt drop bits */
        assert(m.gpu_reads == 1u);
        assert(m.keepalive == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
    }

    /* 2b. Keepalive-only read (oob_acquire=NULL, used by ringRead/preemptRead) fails closed without OOB wake. */
    {
        struct sheng_gpu_ifpc_guard_ops ro_ops = guard_ops;
        ro_ops.oob_acquire = NULL;
        ro_ops.oob_release = NULL;
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x0u,
            .fence_ctrl = 0x1u,
            .gpu_reg_val = 0xdeadbeefu,
            .oob_wake_ok = 1,
        };
        sheng_gpu_ifpc_keepalive_t ka = {0};
        uint32_t out = 0x11111111u;
        assert(sheng_gpu_ifpc_fenced_read(&ro_ops, &m, &ka, 0x08a0u, &out) < 0);
        assert(out == 0u && m.gpu_reads == 0u && m.oob_acquires == 0u && m.ahb_clears == 0u);
        assert(m.keepalive == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
    }

    /* 2c. A740 IFPC restore register list includes UCHE_CMDQ_CONFIG, CP_AHB_CNTL, CP_LPAC_PROTECT_CNTL. */
    {
        assert(SHENG_A740_IFPC_REG_COUNT == 61u);
        int has_uche = 0, has_ahb = 0, has_lpac = 0;
        for (unsigned i = 0; i < SHENG_A740_IFPC_REG_COUNT; ++i) {
            if (ShengA740IfpcRegs[i] == 0x00000e3cu) has_uche = 1;
            if (ShengA740IfpcRegs[i] == 0x0000098du) has_ahb = 1;
            if (ShengA740IfpcRegs[i] == 0x00000b09u) has_lpac = 1;
        }
        assert(has_uche && has_ahb && has_lpac);
    }

    /* 3. Collapsed GX when OOB wake fails -> fails closed with ZERO raw GX MMIO touches. */
    {
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x1u,
            .fence_ctrl = 0x1u,
            .gpu_reg_val = 0xdeadcafeu,
            .oob_wake_ok = 0,
        };
        sheng_gpu_ifpc_keepalive_t ka = {0};
        uint32_t out = 0xaaaaaaaau;
        assert(sheng_gpu_ifpc_fenced_read(&guard_ops, &m, &ka, 0x0210u * 4u, &out) < 0);
        assert(out == 0u);
        assert(m.gpu_reads == 0u);
        assert(m.oob_acquires == 1u && m.oob_releases == 0u);
        assert(m.keepalive == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
    }

    /* 4. evaluate_restart ignores sticky 0x23b13 drop bits when GX is live & unfenced, and fails closed under live GMU IFPC/ACD. */
    {
        struct mock_gpu m = { .gx_status = 0u, .ahb_status = 0x3u, .fence_ctrl = 0u };
        struct sheng_gpu_restart_gate_result res;
        sheng_gpu_ifpc_evaluate_restart(&base_ops, &m, 1, 1, 1, &res);
        assert(res.verdict == SHENG_GPU_RESTART_FAIL_CLOSED_GMU);
        assert(res.gx_readable == 1 && res.restore_ifpc_on_fail == 0);

        sheng_gpu_ifpc_evaluate_restart(&base_ops, &m, 0, 1, 0, &res);
        assert(res.verdict == SHENG_GPU_RESTART_ALLOW_SW_RESET);
        assert(res.gx_readable == 1);

        sheng_gpu_ifpc_evaluate_restart(&base_ops, &m, 1, 0, 1, &res);
        assert(res.verdict == SHENG_GPU_RESTART_ABORT_OOB_FAILED);
        assert(res.gx_readable == 0 && res.keep_ifpc_active == 1);
    }

    /* 5. Load-gated IFPC pause/resume hysteresis + light-compositor 500 ms resume + immediate panel_off resume. */
    assert(sheng_gpu_ifpc_should_pause(5u, 1u, 100u, 0, 0, 0, 0) == 1);
    assert(sheng_gpu_ifpc_should_pause(1u, 1u, 50u, 0, 0, 100000000ull, 1) == 1);
    assert(sheng_gpu_ifpc_should_pause(1u, 1u, 50u, 0, 0, 200000000ull, 1) == 0);
    assert(sheng_gpu_ifpc_should_pause(8u, 1u, 900u, 1, 1, 0, 1) == 0);
    /* Sustained 1-2% busy 120 Hz compositor (quiet_ns == 0) resumes IFPC at light_ns >= 500 ms and stays resumed. */
    assert(sheng_gpu_ifpc_should_pause_ex(1u, 1u, 20u, 0, 0, 0ull, 499000000ull, 1) == 1);
    assert(sheng_gpu_ifpc_should_pause_ex(1u, 1u, 20u, 0, 0, 0ull, 500000000ull, 1) == 0);
    assert(sheng_gpu_ifpc_should_pause_ex(2u, 1u, 79u, 0, 0, 0ull, 500000000ull, 1) == 0);
    assert(sheng_gpu_ifpc_should_pause_ex(1u, 1u, 20u, 0, 0, 0ull, 500000000ull, 0) == 0);
    /* Busy >= 80 pm, cur_level >= 3, or active_render == 1 must NOT resume via light_ns. */
    assert(sheng_gpu_ifpc_should_pause_ex(1u, 1u, 80u, 0, 0, 0ull, 900000000ull, 1) == 1);
    assert(sheng_gpu_ifpc_should_pause_ex(3u, 1u, 20u, 0, 0, 0ull, 900000000ull, 1) == 1);
    assert(sheng_gpu_ifpc_should_pause_ex(1u, 1u, 20u, 1, 0, 0ull, 900000000ull, 1) == 1);

    /* 6. irq_poll_fence waits up to 500 us (A740 GMU IFPC wake takes ~200-400 us). */
    {
        struct mock_gpu m = { .fence_ctrl = 1u, .fence_open_after_polls = 350u };
        assert(sheng_gpu_ifpc_irq_poll_fence(&base_ops, &m) == 0);
        assert(m.fence_polls == 350u);
    }

    /* 7. fenced_write_safe polls AO_AHB_FENCE_CTRL==0 BEFORE clearing ONLY drop_mask in 0x23b14. */
    {
        struct mock_gpu m = {
            .gx_status = 0u,
            .ahb_status = 0x3u, /* both bit 0 and bit 1 initially set */
            .fence_ctrl = 1u,
            .fence_open_after_polls = 25u,
            .oob_wake_ok = 1,
        };
        uint32_t retries = 0u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&guard_ops, &m, 0x0807u, 0x42u, 0x1u, &retries) == 0);
        assert(retries == 1u);
        assert(m.clear_while_fenced == 0u);
        assert(m.last_ahb_clear_mask == 0x1u);
        assert(m.ahb_status == 0x2u); /* bit 1 untouched */
        assert(m.gpu_writes == 2u && m.gpu_writes_landed == 1u && m.gpu_reg_val == 0x42u);
        assert(m.oob_acquires == 0u && m.oob_releases == 0u);
    }

    /* 7a. Normal awake fast-path lands in 1 write with 0 retries and 0 OOB calls. */
    {
        struct mock_gpu m = {
            .gx_status = 0u,
            .ahb_status = 0u,
            .fence_ctrl = 0u,
            .oob_wake_ok = 1,
        };
        uint32_t retries = 99u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&guard_ops, &m, 0x0807u, 0x1234u, 0x1u, &retries) == 0);
        assert(retries == 0u);
        assert(m.gpu_writes == 1u && m.gpu_writes_landed == 1u && m.gpu_reg_val == 0x1234u);
        assert(m.ahb_clears == 0u && m.oob_acquires == 0u && m.oob_releases == 0u);
    }

    /* 7b. Stale WRITEDROPPED0 suppressing initial edge wakes on re-kick edge in fast loop without OOB. */
    {
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x1u,
            .fence_ctrl = 1u,
            .wake_on_drop_edge = 1,
            .oob_wake_ok = 1,
        };
        uint32_t retries = 0u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&guard_ops, &m, 0x0807u, 0x99u, 0x1u, &retries) == 0);
        assert(retries == 2u);
        assert(m.gpu_writes_landed == 1u && m.gpu_reg_val == 0x99u);
        assert(m.ahb_status == 0u && m.fence_ctrl == 0u && m.gx_status == 0u);
        assert(m.oob_acquires == 0u && m.oob_releases == 0u);
    }

    /* 7c. fx_t19 regression: GX collapsed & stale WRITEDROPPED0 prevents auto-wake -> escalates to
     *     GMU_OOB_GPU_SET, wakes GX, clears ONLY drop_mask, lands CP_RB_WPTR & preempt reg cleanly,
     *     releases OOB, and returns 0. */
    {
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x3u, /* bit 0 + bit 1 both set */
            .fence_ctrl = 0x1u,
            .oob_wake_ok = 1,
        };
        uint32_t retries = 0u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&guard_ops, &m, 0x0807u, 0x5678u, 0x1u, &retries) == 0);
        assert(m.oob_acquires == 1u && m.oob_releases == 1u && m.oob_release_calls == 1u);
        assert(m.oob_acquire_seq > 0u && m.oob_acquire_seq < m.gx_write_land_seq &&
               m.gx_write_land_seq < m.oob_release_seq);
        assert(m.last_ahb_clear_mask == 0x1u);
        assert(m.ahb_status == 0x2u); /* bit 1 untouched */
        assert(m.gpu_writes_landed == 1u && m.gpu_reg_val == 0x5678u);
        assert(m.fence_ctrl == 0u && m.gx_status == 0u);
    }
    {
        /* Same OOB fallback for preemption trigger register 0x8a0 (drop_mask = 0x2). */
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x3u,
            .fence_ctrl = 0x1u,
            .oob_wake_ok = 1,
        };
        uint32_t retries = 0u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&guard_ops, &m, 0x08a0u, 0x341u, 0x2u, &retries) == 0);
        assert(m.oob_acquires == 1u && m.oob_releases == 1u);
        assert(m.last_ahb_clear_mask == 0x2u);
        assert(m.ahb_status == 0x1u); /* bit 0 untouched */
        assert(m.gpu_writes_landed == 1u && m.gpu_reg_val == 0x341u);
    }

    /* 7d. 300 us IFPC hysteresis race: GX re-collapses between poll and retry write while lockless ->
     *     OOB fallback holds GX awake and lands the write cleanly with 0. */
    {
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x1u,
            .fence_ctrl = 0x1u,
            .recollapse_without_oob = 1,
            .oob_wake_ok = 1,
        };
        uint32_t retries = 0u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&guard_ops, &m, 0x0807u, 0xbeefu, 0x1u, &retries) == 0);
        assert(m.oob_acquires == 1u && m.oob_releases == 1u);
        assert(m.oob_acquire_seq > 0u && m.oob_acquire_seq < m.gx_write_land_seq &&
               m.gx_write_land_seq < m.oob_release_seq);
        assert(m.gpu_writes_landed == 1u && m.gpu_reg_val == 0xbeefu);
        assert(m.ahb_status == 0u && m.fence_ctrl == 0u);
    }

    /* 7e. Non-sleepable context (oob_acquire == NULL): bounded retries without OOB, returns -3 cleanly. */
    {
        struct sheng_gpu_ifpc_guard_ops nosleep_ops = guard_ops;
        nosleep_ops.oob_acquire = NULL;
        nosleep_ops.oob_release = NULL;
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x1u,
            .fence_ctrl = 0x1u,
            .oob_wake_ok = 1,
        };
        uint32_t retries = 0u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&nosleep_ops, &m, 0x0807u, 0x77u, 0x1u, &retries) == -3);
        assert(retries == 4u);
        assert(m.oob_acquires == 0u && m.oob_releases == 0u);
        assert(m.gpu_writes == 4u && m.gpu_writes_landed == 0u); /* bounded, never 200 blind writes */
    }

    /* 7f. OOB fallback failure (oob_wake_ok == 0) returns -3 cleanly without calling oob_release. */
    {
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x1u,
            .fence_ctrl = 0x1u,
            .oob_wake_ok = 0,
        };
        uint32_t retries = 0u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&guard_ops, &m, 0x0807u, 0x77u, 0x1u, &retries) == -3);
        assert(m.oob_acquires == 1u && m.oob_releases == 0u && m.oob_release_calls == 0u);
        assert(m.gpu_writes_landed == 0u);
    }

    /* 7g. OOB acquire succeeds with did_set_oob == 0 (IFPC already disabled under gIfpc.lock) ->
     *     still invokes oob_release(cookie, 0) to unlock gIfpc.lock and lands write cleanly. */
    {
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0x1u,
            .fence_ctrl = 0x1u,
            .oob_wake_ok = 1,
            .oob_skip_set = 1,
        };
        uint32_t retries = 0u;
        assert(sheng_gpu_ifpc_fenced_write_safe(&guard_ops, &m, 0x0807u, 0xcafeu, 0x1u, &retries) == 0);
        assert(m.oob_acquires == 1u && m.oob_releases == 0u && m.oob_release_calls == 1u);
        assert(m.gpu_writes_landed == 1u && m.gpu_reg_val == 0xcafeu);
    }

    /* 8. Refcounted keepalive across nested load-pause + IRQ holder. */
    {
        struct mock_gpu m = {0};
        sheng_gpu_ifpc_keepalive_t ka = {0};
        assert(sheng_gpu_ifpc_keepalive_acquire(&guard_ops, &m, &ka) == 0);
        assert(m.keepalive == 1u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 1u);
        assert(sheng_gpu_ifpc_keepalive_acquire(&guard_ops, &m, &ka) == 0);
        assert(m.keepalive == 1u && m.keepalive_ons == 1u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 2u);
        assert(sheng_gpu_ifpc_keepalive_release(&guard_ops, &m, &ka) == 0);
        assert(m.keepalive == 1u && m.keepalive_offs == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 1u);
        assert(sheng_gpu_ifpc_keepalive_release(&guard_ops, &m, &ka) == 0);
        assert(m.keepalive == 0u && m.keepalive_offs == 1u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
    }

    /* 9. Refcounted GMU_OOB_GPU_SET state machine:
     *    - nesting 0->1->2->1->0 asserts OOB once on 0->1 and clears once on 1->0
     *    - ifpcPauseForLoad() + nested fenced_mmio() + ifpcResumeFromLoad() never clears OOB early
     *    - 0->1 failure calls clear_oob, leaves refcount=0, and fails closed with ZERO GX reads
     *    - active dropping 1->0 while held still clears OOB cleanly on final release */
    {
        struct mock_gpu m = {
            .gx_status = 0x3u,
            .ahb_status = 0u,
            .fence_ctrl = 0x1u,
            .gpu_reg_val = 0xaabbccddu,
        };
        sheng_gpu_ifpc_state_t st = {.active = 1u};
        sheng_gpu_ifpc_keepalive_t ka = {0};
        g_ref_state = &st;
        g_ref_mock = &m;
        const struct sheng_gpu_ifpc_guard_ops ref_ops = {
            .base = &base_ops,
            .write_gmu = mock_write_gmu,
            .irq_disable = NULL,
            .irq_restore = NULL,
            .oob_acquire = ref_oob_acquire,
            .oob_release = ref_oob_release,
        };

        /* Pause acquires ref 0->1 */
        int pause_ref = 0;
        assert(sheng_gpu_ifpc_oob_acquire_locked(&st, mock_hw_set_oob, mock_hw_clear_oob, &m, &pause_ref) == 0);
        assert(pause_ref == 1 && st.oob_refcount == 1u && st.oob_hw_held == 1u);
        assert(m.hw_oob_sets == 1u && m.hw_oob_clears == 0u && m.hw_oob_on == 1);
        st.load_paused_oob = 1u;

        /* Nested fenced_read takes 1->2->1 without dropping HW OOB */
        uint32_t out = 0u;
        assert(sheng_gpu_ifpc_fenced_read(&ref_ops, &m, &ka, 0x08a0u, &out) == 0);
        assert(out == 0xaabbccddu && m.gpu_reads == 1u);
        assert(st.oob_refcount == 1u && st.oob_hw_held == 1u);
        assert(m.hw_oob_sets == 1u && m.hw_oob_clears == 0u && m.hw_oob_on == 1);

        /* Resume drops 1->0 and clears HW OOB */
        st.load_paused_oob = 0u;
        sheng_gpu_ifpc_oob_release_locked(&st, mock_hw_clear_oob, &m);
        assert(st.oob_refcount == 0u && st.oob_hw_held == 0u);
        assert(m.hw_oob_sets == 1u && m.hw_oob_clears == 1u && m.hw_oob_on == 0);

        /* Fail-closed when 0->1 OOB fails: clear_oob invoked, refcount=0, zero GX reads */
        m.hw_oob_fail = 1;
        m.gpu_reads = 0u;
        m.hw_oob_sets = 0u;
        m.hw_oob_clears = 0u;
        out = 0xdeadbeefu;
        assert(sheng_gpu_ifpc_fenced_read(&ref_ops, &m, &ka, 0x08a0u, &out) < 0);
        assert(out == 0u && m.gpu_reads == 0u);
        assert(m.hw_oob_sets == 1u && m.hw_oob_clears == 1u && m.hw_oob_on == 0);
        assert(st.oob_refcount == 0u && st.oob_hw_held == 0u);

        /* Dropping active 1->0 while a ref is held still clears HW OOB on final release */
        m.hw_oob_fail = 0;
        m.hw_oob_sets = 0u;
        m.hw_oob_clears = 0u;
        int r1 = 0, r2 = 0;
        assert(sheng_gpu_ifpc_oob_acquire_locked(&st, mock_hw_set_oob, mock_hw_clear_oob, &m, &r1) == 0);
        assert(sheng_gpu_ifpc_oob_acquire_locked(&st, mock_hw_set_oob, mock_hw_clear_oob, &m, &r2) == 0);
        assert(r1 == 1 && r2 == 1 && st.oob_refcount == 2u && m.hw_oob_sets == 1u);
        st.active = 0u;
        sheng_gpu_ifpc_oob_release_locked(&st, mock_hw_clear_oob, &m);
        assert(st.oob_refcount == 1u && m.hw_oob_clears == 0u && m.hw_oob_on == 1);
        sheng_gpu_ifpc_oob_release_locked(&st, mock_hw_clear_oob, &m);
        assert(st.oob_refcount == 0u && st.oob_hw_held == 0u && m.hw_oob_clears == 1u && m.hw_oob_on == 0);

        /* Releasing at 0 is a safe no-op */
        sheng_gpu_ifpc_oob_release_locked(&st, mock_hw_clear_oob, &m);
        assert(st.oob_refcount == 0u && m.hw_oob_clears == 1u);

        /* Inactive state with 0 refs is a no-op returning did_take_ref=0 */
        int r0 = 1;
        assert(sheng_gpu_ifpc_oob_acquire_locked(&st, mock_hw_set_oob, mock_hw_clear_oob, &m, &r0) == 0);
        assert(r0 == 0 && st.oob_refcount == 0u && m.hw_oob_sets == 1u);

        /* Paired acquire while inactive increments refcount without HW OOB, and if active
         * flips 0->1 while held, a second acquirer asserts HW OOB and neither steals the other's ref */
        m.hw_oob_sets = 0u;
        m.hw_oob_clears = 0u;
        m.hw_oob_on = 0;
        st.active = 0u;
        st.oob_refcount = 0u;
        st.oob_hw_held = 0u;
        assert(sheng_gpu_ifpc_oob_acquire_paired_locked(&st, mock_hw_set_oob, mock_hw_clear_oob, &m) == 0);
        assert(st.oob_refcount == 1u && st.oob_hw_held == 0u && m.hw_oob_sets == 0u);
        st.active = 1u;
        assert(sheng_gpu_ifpc_oob_acquire_paired_locked(&st, mock_hw_set_oob, mock_hw_clear_oob, &m) == 0);
        assert(st.oob_refcount == 2u && st.oob_hw_held == 1u && m.hw_oob_sets == 1u && m.hw_oob_on == 1);
        sheng_gpu_ifpc_oob_release_locked(&st, mock_hw_clear_oob, &m);
        assert(st.oob_refcount == 1u && st.oob_hw_held == 1u && m.hw_oob_clears == 0u && m.hw_oob_on == 1);
        sheng_gpu_ifpc_oob_release_locked(&st, mock_hw_clear_oob, &m);
        assert(st.oob_refcount == 0u && st.oob_hw_held == 0u && m.hw_oob_clears == 1u && m.hw_oob_on == 0);

        g_ref_state = NULL;
        g_ref_mock = NULL;
    }

    printf("PASS: gpu_ifpc_host (sticky-0x23b13, OOB wake+clear, fail-closed, restart gate, 500us poll, fenced_write_safe, nested KA, refcounted OOB)\n");
    return 0;
}
