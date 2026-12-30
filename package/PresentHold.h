// SPDX-License-Identifier: BSD-2-Clause-Patent
// When the display driver keeps a finished frame for a later vblank instead of flipping it at once.
//
// The render server of iOS 27 registers no vsync client on this display. It makes frames on a timer of its own, at the shortest refresh
// interval the driver reports, and only waits when its swaps are not taken. The driver can therefore steer it through the swap queue:
//
// 1. Camera pace. With a preview running the render server composes 120 frames a second for a 30 fps picture (latch60: 1200 frames in
//    10 s, also with vsync notifications left out). Without input every div-th vblank shows a frame then; the full queue makes the
//    render server wait. The panel keeps its 120 Hz and a touch or button ends it at the next vblank.
//    The same pace can serve every other picture that moves by itself (Weather: 120 full frames a second, 66 % of the GPU).
// 2. Reserve (experiment). CA_FORCE_TRIPLE_BUFFERED_LATENCY allows a frame two refresh periods, but a frame flipped at once leaves
//    nothing in reserve, so one that is 1 ms late costs a whole period. The first frame after a pause waits for one more vblank and
//    later ones have a period to spare. The cost is one period of latency.
//
// Host test: package/tests/present_hold_host.cpp.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// True while a camera has streamed for `hold` and the last input is as old. `since` keeps the start of the camera run (0 = none).
static inline bool fuxi_camera_rest(uint64_t *since, uint64_t now, uint64_t last_input, bool camera, uint64_t hold)
{
    if (!camera) {
        *since = 0;
        return false;
    }
    if (!*since) *since = now ? now : 1;
    return now >= *since && now - *since >= hold && now >= last_input && now - last_input >= hold;
}

// Divider for the next flip: the camera's while one is at rest, otherwise that of any other picture once the last input is older than
// `idle`. That time has to outlast the slowdown of a list after a fling, which shall keep every vblank. A new input ends it at once.
static inline unsigned fuxi_rest_div(bool camera_rest, unsigned camera_div, unsigned rest_div, uint64_t now, uint64_t last_input, uint64_t idle)
{
    if (camera_rest) return camera_div;
    return now >= last_input && now - last_input >= idle ? rest_div : 1;
}

// Both are asked for the frame that goes to the panel next; true = ask again at the next vblank. `latch` is when the last flip was
// confirmed, `latching` that one is still in flight.
static inline bool fuxi_present_pace(uint64_t vblank, uint64_t latch, uint64_t period, bool latching, unsigned div)
{
    if (div < 2 || !period || !latch) return false;
    if (latching) return true;
    // A flip made now shows one period from the current vblank, hence div - 1. Half a period of tolerance for the time stamps.
    return vblank < latch + (div - 1) * period - period / 2;
}

static inline bool fuxi_present_reserve(uint64_t accepted, uint64_t vblank, uint64_t latch, uint64_t period)
{
    if (!accepted || !period) return false;
    if (accepted <= vblank) return false; // it has waited for a vblank already
    // Late frame in the middle of a movement: holding it would add a second missed vblank.
    if (latch && accepted > latch && accepted - latch < period * 5 / 2) return false;
    return true;
}
