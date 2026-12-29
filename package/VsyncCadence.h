// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which vsync notifications the render server does not get while a camera streams.
//
// CoreAnimation composes once per notification as long as a camera preview runs: 120 times a second for a 30 fps picture (latch56,
// 29 Dec: 1200 frames in 10 s, backboardd at 42 % of a core, the Camera app itself idle). Without input only every div-th
// notification is sent then. The panel keeps its 120 Hz, and any touch or button brings the full rate back at once for `hold`.
// Host test: package/tests/vsync_cadence_host.cpp.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t camera_since; // when the running camera was first seen, 0 = none
    unsigned skipped;      // notifications left out since the last one sent
} FuxiVsyncCadence;

// One vblank at `now`; true = leave its notification out. All times in absolute-time units.
static inline bool fuxi_vsync_cadence_skip(FuxiVsyncCadence *s, uint64_t now, uint64_t last_input, bool camera, uint64_t hold,
                                           unsigned div)
{
    if (!camera) s->camera_since = 0;
    else if (!s->camera_since) s->camera_since = now ? now : 1;
    const bool rest = camera && div > 1 && now >= s->camera_since && now - s->camera_since >= hold &&
                      now >= last_input && now - last_input >= hold;
    if (!rest || s->skipped + 1 >= div) {
        s->skipped = 0;
        return false;
    }
    s->skipped++;
    return true;
}
