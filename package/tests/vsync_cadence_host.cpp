// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for package/VsyncCadence.h.
#include <cassert>
#include <cstdio>

#include "../VsyncCadence.h"

static unsigned sent(FuxiVsyncCadence &s, uint64_t &now, unsigned vblanks, uint64_t input, bool camera, unsigned div)
{
    unsigned n = 0;
    for (unsigned i = 0; i < vblanks; i++, now += 8) n += !fuxi_vsync_cadence_skip(&s, now, input, camera, 2000, div);
    return n;
}

int main()
{
    FuxiVsyncCadence s = {};
    uint64_t now = 100000;
    assert(sent(s, now, 120, 0, false, 2) == 120);        // no camera: every vblank
    assert(sent(s, now, 250, 0, true, 2) == 250);         // the first 2000 units of a camera run keep the full rate
    assert(sent(s, now, 120, 0, true, 2) == 60);          // then every second one
    uint64_t touch = now;
    assert(!fuxi_vsync_cadence_skip(&s, now, touch, true, 2000, 2)); // a touch counts at the very next vblank
    now += 8;
    assert(sent(s, now, 249, touch, true, 2) == 249);
    assert(sent(s, now, 120, touch, true, 2) == 60);
    assert(sent(s, now, 120, touch, true, 4) == 30);
    assert(sent(s, now, 120, touch, true, 1) == 120);     // 1 and 0 turn it off
    assert(sent(s, now, 120, touch, true, 0) == 120);
    assert(!fuxi_vsync_cadence_skip(&s, now, now + 5, true, 2000, 2)); // input newer than the vblank time stamp
    assert(sent(s, now, 10, 0, false, 2) == 10);          // camera off, then on again: the hold starts anew
    assert(sent(s, now, 250, 0, true, 2) == 250);
    assert(sent(s, now, 10, 0, true, 2) == 5);
    // never two in a row left out with div = 2
    bool last = false;
    for (int i = 0; i < 100; i++, now += 8) {
        const bool skip = fuxi_vsync_cadence_skip(&s, now, 0, true, 2000, 2);
        assert(!(skip && last));
        last = skip;
    }
    puts("vsync_cadence_host: OK");
}
