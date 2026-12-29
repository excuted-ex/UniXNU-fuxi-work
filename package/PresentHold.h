// SPDX-License-Identifier: BSD-2-Clause-Patent
// One frame in reserve while the screen moves.
//
// The render server runs with CA_FORCE_TRIPLE_BUFFERED_LATENCY: it may finish a frame up to two refresh periods after it started it.
// The display driver flips every frame as soon as it can, so an animation runs with nothing in reserve and a frame that is 1 ms late
// (the median late frame in Control Center, latch53) leaves the panel on the old picture for a whole period. The first frame after a
// pause is therefore kept for one more vblank. From then on each frame is ready one period before its turn and small delays do not show.
// The cost is one period (8.3 ms) more latency. Host test: package/tests/present_hold_host.cpp.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Asked for the frame that goes to the panel next, when no flip is pending; false = flip now.
static inline bool fuxi_present_hold_decide(uint64_t accepted, uint64_t vblank, uint64_t latch, uint64_t period)
{
    if (!accepted || !vblank || !period) return false;
    if (accepted <= vblank) return false;                 // it has waited for a vblank already
    if (accepted - vblank > period + period / 2) return false; // no recent vblank: nothing to line up with
    // Late frame in the middle of a movement: holding it would add a second missed vblank.
    if (latch && accepted > latch && accepted - latch < period * 5 / 2) return false;
    return true;
}
