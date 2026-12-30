/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The shared system cache of the SM8550 (LLCC v4.1, 8 MiB in 4 banks) for the clients other than the GPU (GpuLlcc.h).
 *
 * Linux (drivers/soc/qcom/llcc-qcom.c, sm8550_data) programs and activates five slices when its driver starts, on every device: the
 * processors, their table walks, those of the system SMMU, the write cache and LCPDARE. The boot loader's state is not documented, so the
 * state is read first. A slice that already has a configuration keeps it; an empty one gets Linux's. Register encodings are those of
 * _qcom_llcc_cfg_program() and llcc_update_act_ctrl() for versions 4.1 to 5.x. */
#ifndef FUXI_SYSTEM_CACHE_H
#define FUXI_SYSTEM_CACHE_H

#include <stdbool.h>
#include <stdint.h>

enum {
    FUXI_SC_BASE = 0x25000000u,         /* bank n at n * FUXI_SC_BANK_STRIDE; the fifth window writes to all banks */
    FUXI_SC_BANK_STRIDE = 0x200000u,
    FUXI_SC_WINDOW = 0x38000u,
    FUXI_SC_BANKS = 4u,
    FUXI_SC_BROADCAST = 4u,
    FUXI_SC_VERSION = 0x34000u,
    FUXI_SC_STATUS0 = 0x3400cu,
    FUXI_SC_ATTR0 = 0x21000u,           /* + 8 * slice: reserved ways */
    FUXI_SC_ATTR1 = 0x21004u,           /* + 8 * slice: mode, fixed size, priority, lines a bank */
    FUXI_SC_ATTR2 = 0x21100u,           /* + 4 * slice: bonus ways */
    FUXI_SC_DIS_CAP_ALLOC = 0x21f00u,
    FUXI_SC_ONEWAY = 0x21f1cu,
    FUXI_SC_WRSC_EN = 0x21f20u,
    FUXI_SC_WRSC_CACHEABLE = 0x21f2cu,
    FUXI_SC_VICT_PRIO = 0x21f30u,
    FUXI_SC_ACTIVE = 1u,
    FUXI_SC_INACTIVE = 2u,
    FUXI_SC_COMPLETE = 0x10u,
    FUXI_SC_POLLS = 200u,
    FUXI_SC_SLICES = 5u,
};

typedef struct {
    uint8_t id;
    uint8_t priority;
    uint8_t fixed;
    uint8_t write_scid;
    uint8_t oneway_and_victim;
    uint16_t kib;
} FuxiScSlice;

/* The slices with activate_on_init, the processors' first. */
static const FuxiScSlice fuxi_sc_slices[FUXI_SC_SLICES] __attribute__((unused)) = {
    {1u, 1u, 0u, 1u, 0u, 5120u},        /* CPUSS */
    {5u, 1u, 1u, 0u, 0u, 512u},         /* CPUHWT */
    {18u, 1u, 1u, 0u, 0u, 768u},        /* MMUHWT */
    {31u, 1u, 1u, 0u, 0u, 512u},        /* WRCACHE */
    {30u, 4u, 1u, 0u, 1u, 128u},        /* LCPDARE */
};

/* window: 0 to 3 a bank, FUXI_SC_BROADCAST all of them (the only one written). */
typedef struct {
    void *cookie;
    uint32_t (*read)(void *cookie, unsigned window, uint32_t offset);
    void (*write)(void *cookie, uint32_t offset, uint32_t value);
    void (*delay_us)(void *cookie, unsigned us);
} FuxiScIo;

typedef enum {
    FUXI_SC_OK = 0,
    FUXI_SC_ALREADY = 1,        /* it was in the wanted state */
    FUXI_SC_BAD_VERSION = -1,
    FUXI_SC_BANKS_DIFFER = -2,
    FUXI_SC_BAD_STATE = -3,     /* neither active nor inactive, or reserved ways that Linux does not set */
    FUXI_SC_NOT_TAKEN = -4,     /* the configuration did not read back */
    FUXI_SC_TIMEOUT = -5,
} FuxiScResult;

static inline bool fuxi_sc_supported(const FuxiScIo *io)
{
    const uint32_t version = io->read(io->cookie, 0u, FUXI_SC_VERSION);
    return version >= 0x04010000u && version < 0x06000000u && (io->read(io->cookie, 0u, FUXI_SC_STATUS0) >> 28) == FUXI_SC_BANKS;
}

static inline uint32_t fuxi_sc_attr1(const FuxiScSlice *s)
{
    return ((uint32_t)s->kib * 1024u / FUXI_SC_BANKS / 64u) << 16 | (uint32_t)s->priority << 4 | (uint32_t)s->fixed << 3;
}

static inline uint32_t fuxi_sc_status(const FuxiScIo *io, unsigned bank, unsigned id)
{
    return io->read(io->cookie, bank, id * 0x1000u + 4u);
}

/* The value every bank has at an offset; false when they differ. */
static inline bool fuxi_sc_same(const FuxiScIo *io, uint32_t offset, uint32_t mask, uint32_t *value)
{
    *value = io->read(io->cookie, 0u, offset) & mask;
    for (unsigned b = 1u; b < FUXI_SC_BANKS; b++) {
        if ((io->read(io->cookie, b, offset) & mask) != *value) return false;
    }
    return true;
}

static inline void fuxi_sc_bit(const FuxiScIo *io, uint32_t offset, unsigned id, bool on)
{
    const uint32_t was = io->read(io->cookie, 0u, offset), bit = 1u << id;
    const uint32_t want = on ? was | bit : was & ~bit;
    if (want != was) io->write(io->cookie, offset, want);
}

/* llcc_slice_activate() and llcc_slice_deactivate(), with Linux's configuration for a slice that has none. */
static inline FuxiScResult fuxi_sc_set(const FuxiScIo *io, const FuxiScSlice *s, bool on)
{
    uint32_t state, attr0, attr1, attr2;

    if (!fuxi_sc_supported(io)) return FUXI_SC_BAD_VERSION;
    if (!fuxi_sc_same(io, s->id * 0x1000u + 4u, 3u, &state) || !fuxi_sc_same(io, FUXI_SC_ATTR0 + 8u * s->id, UINT32_MAX, &attr0) ||
        !fuxi_sc_same(io, FUXI_SC_ATTR1 + 8u * s->id, UINT32_MAX, &attr1) ||
        !fuxi_sc_same(io, FUXI_SC_ATTR2 + 4u * s->id, UINT32_MAX, &attr2)) {
        return FUXI_SC_BANKS_DIFFER;
    }
    if ((state != FUXI_SC_ACTIVE && state != FUXI_SC_INACTIVE) || attr0 == UINT32_MAX) return FUXI_SC_BAD_STATE;
    if (state == (on ? FUXI_SC_ACTIVE : FUXI_SC_INACTIVE)) return FUXI_SC_ALREADY;
    if (on && attr1 == 0u && attr2 == 0u) {
        if (attr0 != 0u) return FUXI_SC_BAD_STATE;
        io->write(io->cookie, FUXI_SC_ATTR1 + 8u * s->id, fuxi_sc_attr1(s));
        io->write(io->cookie, FUXI_SC_ATTR2 + 4u * s->id, 0xffffffu);
        fuxi_sc_bit(io, FUXI_SC_DIS_CAP_ALLOC, s->id, false);
        fuxi_sc_bit(io, FUXI_SC_ONEWAY, s->id, s->oneway_and_victim != 0u);
        fuxi_sc_bit(io, FUXI_SC_VICT_PRIO, s->id, s->oneway_and_victim != 0u);
        fuxi_sc_bit(io, FUXI_SC_WRSC_EN, s->id, s->write_scid != 0u);
        fuxi_sc_bit(io, FUXI_SC_WRSC_CACHEABLE, s->id, false);
        if (!fuxi_sc_same(io, FUXI_SC_ATTR1 + 8u * s->id, UINT32_MAX, &attr1) || attr1 != fuxi_sc_attr1(s) ||
            !fuxi_sc_same(io, FUXI_SC_ATTR2 + 4u * s->id, UINT32_MAX, &attr2) || attr2 != 0xffffffu) {
            return FUXI_SC_NOT_TAKEN;
        }
    }
    const uint32_t opcode = on ? 1u << 1 : 2u << 1, want = on ? FUXI_SC_ACTIVE : FUXI_SC_INACTIVE;
    io->write(io->cookie, s->id * 0x1000u, opcode | 1u);
    io->write(io->cookie, s->id * 0x1000u, opcode);
    for (unsigned n = 0u; n < FUXI_SC_POLLS; n++) {
        unsigned done = 0u;
        for (unsigned b = 0u; b < FUXI_SC_BANKS; b++) {
            done += (fuxi_sc_status(io, b, s->id) & (FUXI_SC_COMPLETE | 3u)) == (FUXI_SC_COMPLETE | want);
        }
        if (done == FUXI_SC_BANKS) {
            io->write(io->cookie, s->id * 0x1000u + 8u, 1u);
            return FUXI_SC_OK;
        }
        io->delay_us(io->cookie, 1u);
    }
    return FUXI_SC_TIMEOUT;
}

#endif
