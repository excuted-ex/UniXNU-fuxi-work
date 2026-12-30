/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test of package/SystemCache.h against a model of the LLCC's four banks. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "SystemCache.h"

struct Model { uint32_t reg[4][FUXI_SC_WINDOW / 4]; unsigned writes; bool stuck, read_only; };

static uint32_t rd(void *c, unsigned w, uint32_t off) { assert(w < 4u && off < FUXI_SC_WINDOW && !(off & 3u)); return ((struct Model *)c)->reg[w][off / 4]; }
static void wr(void *c, uint32_t off, uint32_t v)
{
    struct Model *m = c;
    assert(off < FUXI_SC_WINDOW && !(off & 3u));
    m->writes++;
    for (unsigned b = 0; b < 4 && !m->read_only; b++) {
        const uint32_t old = m->reg[b][off / 4];
        m->reg[b][off / 4] = v;
        if (off < 0x20000u && (off & 0xfffu) == 0u && (old & 1u) && !(v & 1u) && !m->stuck)      /* the trigger falls */
            m->reg[b][off / 4 + 1] = 0x10u | (v == 2u ? 1u : 2u);
        if (off < 0x20000u && (off & 0xfffu) == 8u && v == 1u) m->reg[b][off / 4 - 1] &= ~0x10u;
    }
}
static void delay(void *c, unsigned us) { (void)c; (void)us; }

static void boot(struct Model *m)
{
    memset(m, 0, sizeof(*m));
    for (unsigned b = 0; b < 4; b++) {
        m->reg[b][FUXI_SC_VERSION / 4] = 0x04010000u;
        m->reg[b][FUXI_SC_STATUS0 / 4] = 4u << 28;
        m->reg[b][FUXI_SC_VICT_PRIO / 4] = 0xffffffffu;
        for (unsigned s = 0; s < 32; s++) m->reg[b][s * 0x400u + 1u] = 2u;
    }
}

int main(void)
{
    static struct Model m;
    const FuxiScIo io = {&m, rd, wr, delay};
    const FuxiScSlice *cpu = &fuxi_sc_slices[0];

    boot(&m);
    assert(cpu->id == 1u && fuxi_sc_attr1(cpu) == 0x50000010u);                 /* 5120 KiB: 0x5000 lines in each of four banks */
    assert(fuxi_sc_attr1(&fuxi_sc_slices[2]) == 0x0c000018u);                   /* 768 KiB, fixed */
    for (unsigned i = 0; i < FUXI_SC_SLICES; i++) assert(fuxi_sc_set(&io, &fuxi_sc_slices[i], true) == FUXI_SC_OK);
    for (unsigned b = 0; b < 4; b++) {
        assert(m.reg[b][0x21008u / 4] == 0u && m.reg[b][0x2100cu / 4] == 0x50000010u && m.reg[b][0x21104u / 4] == 0xffffffu);
        assert(m.reg[b][FUXI_SC_WRSC_EN / 4] == 1u << 1 && m.reg[b][FUXI_SC_ONEWAY / 4] == 1u << 30);
        assert(m.reg[b][FUXI_SC_VICT_PRIO / 4] == ~(1u << 1 | 1u << 5 | 1u << 18 | 1u << 31));
        assert((m.reg[b][0x1004u / 4] & 0x13u) == 1u);
    }
    unsigned n = m.writes;
    assert(fuxi_sc_set(&io, cpu, true) == FUXI_SC_ALREADY && m.writes == n);
    assert(fuxi_sc_set(&io, cpu, false) == FUXI_SC_OK && (m.reg[3][0x1004u / 4] & 3u) == 2u);
    assert(m.reg[0][0x2100cu / 4] == 0x50000010u);                              /* the configuration stays */
    n = m.writes;
    assert(fuxi_sc_set(&io, cpu, true) == FUXI_SC_OK && m.writes == n + 3u);    /* only trigger, trigger off, clear */

    boot(&m); m.reg[2][0x1004u / 4] = 1u;
    assert(fuxi_sc_set(&io, cpu, true) == FUXI_SC_BANKS_DIFFER && m.writes == 0u);
    boot(&m); for (unsigned b = 0; b < 4; b++) m.reg[b][FUXI_SC_VERSION / 4] = 0x06000000u;
    assert(fuxi_sc_set(&io, cpu, true) == FUXI_SC_BAD_VERSION && m.writes == 0u);
    boot(&m); for (unsigned b = 0; b < 4; b++) m.reg[b][0x1004u / 4] = 0u;
    assert(fuxi_sc_set(&io, cpu, true) == FUXI_SC_BAD_STATE && m.writes == 0u);
    boot(&m); m.read_only = true;                                               /* the secure world keeps the registers */
    assert(fuxi_sc_set(&io, cpu, true) == FUXI_SC_NOT_TAKEN);
    boot(&m); m.stuck = true;
    assert(fuxi_sc_set(&io, cpu, true) == FUXI_SC_TIMEOUT);
    printf("PASS: system_cache_host\n");
    return 0;
}
