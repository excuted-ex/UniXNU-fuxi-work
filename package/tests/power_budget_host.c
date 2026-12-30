/* Host test of PowerBudget.h: a burst passes, a lasting load settles at the budget, and the limit goes away afterwards. */
#include <assert.h>
#include <stdio.h>
#include "PowerBudget.h"

/* A made-up gold domain: 700 to 1000 mV over the range, four busy CPUs. */
static uint32_t load(uint32_t khz) { return 4u * fuxi_pb_cpu_uw(1, khz, 700u + 300u * (khz / 1000u) / 2803u, 1000); }

int main(void)
{
    const uint32_t top = 2803200;
    assert(fuxi_pb_cpu_uw(1, 2000000, 1000, 500) == 270000);
    assert(fuxi_pb_cpu_uw(0, 2000000, 1000, 0) == 0);
    struct fuxi_power_budget s = {0, FUXI_PB_ONE};
    for (int i = 0; i < 1000; ++i) assert(fuxi_pb_step(&s, 0, 8000000, load(top)) == FUXI_PB_ONE);      /* off: no limit */
    assert(s.avg_uw / 1000u > 2900);
    s = (struct fuxi_power_budget){0, FUXI_PB_ONE};
    uint32_t effort = FUXI_PB_ONE, khz = top;
    int first = -1, i = 0;
    for (; i < 2500; ++i) {                                             /* 20 s at 8 ms */
        effort = fuxi_pb_step(&s, 1500, 8000000, load(khz));
        const uint32_t cap = fuxi_pb_cap_khz(1, top, effort);
        khz = cap ? cap : top;
        if (cap && first < 0) first = i;
        if (i > 1250) assert(s.avg_uw > 1425000 && s.avg_uw < 1575000); /* settled within 5 % */
    }
    assert(first * 8 > 400);                                            /* the first 0.4 s run at full speed */
    for (i = 0; fuxi_pb_step(&s, 1500, 8000000, 50000) < FUXI_PB_ONE; ++i) assert(i < 500);     /* free again within 4 s */
    for (i = 0; i < 5000; ++i) effort = fuxi_pb_step(&s, 100, 8000000, load(top));
    assert(effort == FUXI_PB_MIN && fuxi_pb_cap_khz(1, top, effort) == 1171200 && fuxi_pb_cap_khz(2, top, effort) == 1132800);
    assert(fuxi_pb_cap_khz(0, top, effort) == 0);
    printf("power budget: ok (limit after %d ms, settles at %u MHz)\n", first * 8, khz / 1000u);
    return 0;
}
