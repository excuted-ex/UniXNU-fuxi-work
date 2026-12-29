// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for package/PresentHold.h: a model of the queue (one flip in flight, frames accepted a varying time after each vblank).
// The model's source never skips a frame. Whether CoreAnimation keeps its rate with a frame waiting can only be seen on the device.
#include <cassert>
#include <cstdio>
#include <vector>

#include "../PresentHold.h"

static const uint64_t P = 8333;

// Frame i is started at vblank i and accepted `delay[i]` later. Returns the vblanks between consecutive frames shown.
static std::vector<unsigned> run(const std::vector<uint64_t> &delay, bool hold, unsigned &latency)
{
    const uint64_t base = 1000 * P;
    std::vector<uint64_t> accepted, shown;
    for (size_t i = 0; i < delay.size(); i++) {
        uint64_t a = base + i * P + delay[i];
        if (i && a <= accepted.back()) a = accepted.back() + 1;
        accepted.push_back(a);
    }
    size_t next = 0;
    uint64_t latch = 0;
    bool flight = false;
    for (uint64_t v = 0; next < accepted.size() || flight; v++) {
        const uint64_t vb = base + v * P, end = vb + P;
        if (flight) { shown.push_back(v); latch = vb; flight = false; next++; }
        // in this interval: the queue head goes as soon as it is there, unless held
        if (next < accepted.size() && accepted[next] < end) {
            if (!(hold && fuxi_present_hold_decide(accepted[next], vb, latch, P))) flight = true;
        }
        assert(v < 10000);
    }
    std::vector<unsigned> gaps;
    for (size_t i = 1; i < shown.size(); i++) gaps.push_back((unsigned)(shown[i] - shown[i - 1]));
    latency = (unsigned)shown[0];
    return gaps;
}

static unsigned late(const std::vector<unsigned> &g) { unsigned n = 0; for (unsigned x : g) n += x > 1; return n; }

int main()
{
    std::vector<uint64_t> d(200, 5000);
    unsigned lat = 0;
    assert(late(run(d, false, lat)) == 0 && lat == 1);
    assert(late(run(d, true, lat)) == 0 && lat == 2);   // one more vblank, at the start only
    for (size_t i = 10; i < d.size(); i += 10) d[i] = P + 1300; // every tenth frame 1.3 ms late
    assert(late(run(d, false, lat)) >= 1);
    assert(late(run(d, true, lat)) == 0);
    std::vector<uint64_t> big(50, 4000);
    big[20] = 3 * P;                                    // a long stall shows, once
    assert(late(run(big, true, lat)) <= late(run(big, false, lat)));
    // direct rules
    assert(!fuxi_present_hold_decide(0, 100 * P, 0, P));
    assert(!fuxi_present_hold_decide(100 * P, 0, 0, P));
    assert(!fuxi_present_hold_decide(100 * P - 1, 100 * P, 90 * P, P));
    assert(fuxi_present_hold_decide(100 * P + 1, 100 * P, 90 * P, P));
    assert(!fuxi_present_hold_decide(100 * P + 1, 100 * P, 99 * P, P)); // one vblank missed: at once
    assert(!fuxi_present_hold_decide(200 * P, 100 * P, 90 * P, P));     // vblank stopped long ago
    puts("present_hold_host: OK");
}
