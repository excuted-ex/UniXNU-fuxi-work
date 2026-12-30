/* Host test of CameraClock.h. */
#include <assert.h>
#include <stdio.h>
#include "CameraClock.h"

int main(void)
{
    struct fuxi_camclk s = {0};
    uint32_t ran[3] = {787200, 1920000, 1843200}, busy[8] = {100, 100, 100, 500, 500, 500, 500, 0};
    assert(!fuxi_camclk_step(&s, 0, 1, 8000000, ran, busy));            /* switched off */
    assert(!fuxi_camclk_step(&s, 1, 0, 8000000, ran, busy));            /* no camera */
    int on = 0, n = 0;
    while (!on) { on = fuxi_camclk_step(&s, 1, 1, 8000000, ran, busy); ++n; }
    assert(n == 375);                                                   /* the first 3 s stay with the old rule */
    assert(fuxi_camclk_khz(&s, 0, busy, 0) == 600000);                  /* light silver: its minimum */
    assert(fuxi_camclk_khz(&s, 1, busy, 0) == 1200000);                 /* half busy at 1.92 GHz: 960 MHz and a quarter */
    assert(fuxi_camclk_khz(&s, 2, busy, 0) == 748800);                  /* an idle prime core: its minimum */
    assert(fuxi_camclk_khz(&s, 0, busy, 1) == 1228800 && fuxi_camclk_khz(&s, 2, busy, 1) == 1000000);   /* touch */
    ran[1] = 844800; busy[4] = 950;
    fuxi_camclk_step(&s, 1, 1, 8000000, ran, busy);
    assert(fuxi_camclk_khz(&s, 1, busy, 0) == 1555200);                 /* a full window at a low speed: hispeed, not the top */
    ran[1] = 1555200; busy[4] = 1000;
    fuxi_camclk_step(&s, 1, 1, 8000000, ran, busy);
    assert(fuxi_camclk_khz(&s, 1, busy, 0) == 1944000);                 /* still full there: a quarter more */
    busy[4] = 0; for (int c = 3; c < 7; ++c) busy[c] = 0;
    fuxi_camclk_step(&s, 1, 1, 8000000, ran, busy);
    assert(fuxi_camclk_khz(&s, 1, busy, 0) > 537600);                   /* the mean still remembers it */
    for (int i = 0; i < 5; ++i) fuxi_camclk_step(&s, 1, 1, 8000000, ran, busy);
    assert(fuxi_camclk_khz(&s, 1, busy, 0) == 537600);
    assert(!fuxi_camclk_step(&s, 1, 0, 8000000, ran, busy) && !fuxi_camclk_step(&s, 1, 1, 8000000, ran, busy)); /* closed and opened again */
    /* setting 2: the top while the camera opens, a gold minimum for 2 s after a lens change */
    struct fuxi_camclk b = {0};
    assert(!fuxi_camclk_step(&b, 1, 0, 8000000, ran, busy) && !fuxi_camclk_lens(&b, 1, 8000000));       /* no camera: no burst */
    assert(fuxi_camclk_burst_khz(&b, 2, 1) == 0);
    fuxi_camclk_step(&b, 1, 1, 8000000, ran, busy);
    assert(!fuxi_camclk_lens(&b, 1, 8000000));                          /* the event from before was used up */
    assert(fuxi_camclk_burst_khz(&b, 2, 0) == UINT32_MAX && fuxi_camclk_burst_khz(&b, 1, 0) == 0);
    for (int i = 0; i < 400; ++i) { fuxi_camclk_step(&b, 1, 1, 8000000, ran, busy); fuxi_camclk_lens(&b, 1, 8000000); }
    assert(fuxi_camclk_burst_khz(&b, 2, 1) == 0);                       /* a steady preview */
    int lens = 0;
    fuxi_camclk_step(&b, 1, 1, 8000000, ran, busy);
    while (fuxi_camclk_lens(&b, 2, 8000000)) {
        assert(fuxi_camclk_burst_khz(&b, 2, 1) == 2188800 && fuxi_camclk_burst_khz(&b, 2, 0) == 0 && fuxi_camclk_burst_khz(&b, 2, 2) == 0);
        assert(fuxi_camclk_burst_khz(&b, 1, 1) == 0);
        fuxi_camclk_step(&b, 1, 1, 8000000, ran, busy); ++lens;
    }
    assert(lens == 250);
    fuxi_camclk_lens(&b, 3, 8000000);
    fuxi_camclk_step(&b, 1, 0, 8000000, ran, busy);
    assert(!fuxi_camclk_lens(&b, 3, 8000000));                          /* closed in the middle of a change */
    puts("camera clock: ok");
    return 0;
}
