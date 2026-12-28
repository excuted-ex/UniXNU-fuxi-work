// SPDX-License-Identifier: BSD-2-Clause-Patent
// Time from a touch report to the frame that can show it. Host test: scripts/test-touch-latency.py.
#pragma once
#include <stdint.h>

#define FUXI_TOUCH_DOWN 1u     // a finger went down
#define FUXI_TOUCH_UP 2u       // the last finger went up
#define FUXI_TOUCH_REPEAT 4u   // resting position sent again

typedef struct {
    uint32_t taps, tapNoFrame;               // fingers down; of them without a new frame within 500 ms
    uint64_t tapSumUs, tapMaxUs;             // finger down -> latch of the first frame requested after it
    uint32_t frames;                         // frames requested while a finger moved
    uint64_t ageSumUs, ageMaxUs;             // newest position before the request -> latch
    uint32_t ageHist[6];                     // under 12, 16, 20, 25, 33 ms, longer
    uint32_t noNew, one, many;               // new positions since the previous frame: none, one, more
    uint32_t stalls;                         // moving finger, over 25 ms between two latches
    uint64_t stallMaxUs;
} FuxiTouchLag;

// touch: us << 3 | flags, ascending; request / latch: us, ascending latches (0 = not recorded).
static inline void fuxi_touch_lag(const uint64_t *touch, uint32_t touches, uint32_t frames,
                                  void (*frameAt)(const void *, uint32_t, uint64_t *, uint64_t *), const void *ctx, FuxiTouchLag *o)
{
    __builtin_memset(o, 0, sizeof *o);
    uint64_t req = 0, latch = 0;
    uint32_t f = 0;
    for (uint32_t t = 0; t < touches; ++t) {
        if (!(touch[t] & FUXI_TOUCH_DOWN)) continue;
        const uint64_t at = touch[t] >> 3;
        for (; f < frames; ++f) {
            frameAt(ctx, f, &req, &latch);
            if (req >= at && latch > req) break;
        }
        ++o->taps;
        if (f == frames || latch - at > 500000u) { ++o->tapNoFrame; continue; }
        const uint64_t d = latch - at;
        o->tapSumUs += d;
        if (d > o->tapMaxUs) o->tapMaxUs = d;
    }
    uint32_t next = 0, fresh = 0;
    uint64_t newest = 0, prevLatch = 0;
    int moving = 0;   // the previous frame belongs to the same moving finger
    for (f = 0; f < frames; ++f) {
        frameAt(ctx, f, &req, &latch);
        if (!req || latch <= req) { moving = 0; continue; }
        for (; next < touches && (touch[next] >> 3) <= req; ++next) {
            if (touch[next] & (FUXI_TOUCH_DOWN | FUXI_TOUCH_UP)) { moving = 0; newest = 0; fresh = 0; continue; }
            if (touch[next] & FUXI_TOUCH_REPEAT) continue;
            newest = touch[next] >> 3;
            ++fresh;
        }
        if (!newest || req - newest > 50000u) { moving = 0; fresh = 0; prevLatch = latch; continue; }
        const uint64_t age = latch - newest;
        ++o->frames;
        o->ageSumUs += age;
        if (age > o->ageMaxUs) o->ageMaxUs = age;
        ++o->ageHist[age < 12000 ? 0 : age < 16000 ? 1 : age < 20000 ? 2 : age < 25000 ? 3 : age < 33000 ? 4 : 5];
        if (moving) {
            ++*(fresh == 0 ? &o->noNew : fresh == 1 ? &o->one : &o->many);
            const uint64_t gap = latch - prevLatch;
            if (gap > 25000u) ++o->stalls;
            if (gap > o->stallMaxUs) o->stallMaxUs = gap;
        }
        moving = 1;
        fresh = 0;
        prevLatch = latch;
    }
}
