// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for package/PresentHold.h: a model of the queue (one flip in flight, two more frames waiting at most, frames accepted a
// varying time after each vblank). Whether CoreAnimation keeps its rate with a frame waiting can only be seen on the device.
#include <cassert>
#include <cstdio>
#include <vector>

#include "../PresentHold.h"

static const uint64_t P = 8333;
enum Mode { kPlain, kReserve, kPace };

// Frame i is started at vblank i, or later when the queue is full, and accepted delay[i] after that. Returns the vblanks between
// consecutive frames shown; `first` is the vblank that shows frame 0.
static std::vector<unsigned> run(const std::vector<uint64_t> &delay, Mode mode, unsigned div, unsigned &first)
{
    const uint64_t base = 1000 * P;
    std::vector<uint64_t> accepted, shown;
    uint64_t latch = 0;
    size_t started = 0, flipped = 0;
    bool flight = false;
    for (uint64_t v = 0; shown.size() < delay.size(); v++) {
        assert(v < 10000);
        const uint64_t vb = base + v * P;
        if (flight) { shown.push_back(v); latch = vb + 20; flight = false; }
        if (started < delay.size() && started - shown.size() < 3) {
            uint64_t a = vb + delay[started];
            if (started && a <= accepted.back()) a = accepted.back() + 1;
            accepted.push_back(a);
            started++;
        }
        if (flipped < accepted.size() && accepted[flipped] < vb + P) {
            const uint64_t a = accepted[flipped];
            const bool hold = mode == kReserve ? fuxi_present_reserve(a, vb, latch, P)
                            : mode == kPace    ? fuxi_present_pace(vb, latch, P, false, div) : false;
            if (!hold) { flight = true; flipped++; }
        }
    }
    std::vector<unsigned> gaps;
    for (size_t i = 1; i < shown.size(); i++) gaps.push_back((unsigned)(shown[i] - shown[i - 1]));
    first = (unsigned)shown[0];
    return gaps;
}

static unsigned late(const std::vector<unsigned> &g) { unsigned n = 0; for (unsigned x : g) n += x > 1; return n; }

int main()
{
    unsigned first = 0;
    std::vector<uint64_t> d(200, 5000);
    assert(late(run(d, kPlain, 1, first)) == 0 && first == 1);
    assert(late(run(d, kReserve, 1, first)) == 0 && first == 2); // one more vblank, at the start only
    d[50] = P + 1300;                                            // one frame 1.3 ms late
    assert(late(run(d, kPlain, 1, first)) == 1);
    assert(late(run(d, kReserve, 1, first)) == 0);
    std::vector<uint64_t> big(50, 4000);
    big[20] = 3 * P;                                             // a long stall shows, but holding does not add to it
    assert(late(run(big, kReserve, 1, first)) <= late(run(big, kPlain, 1, first)));
    for (unsigned div : {2u, 3u, 4u}) {                          // camera pace: exactly every div-th vblank
        const std::vector<unsigned> g = run(std::vector<uint64_t>(60, 3000), kPace, div, first);
        assert(first == 1);
        for (unsigned x : g) assert(x == div);
    }
    for (unsigned x : run(std::vector<uint64_t>(60, 3000), kPace, 1, first)) assert(x == 1);
    // pace rules
    assert(!fuxi_present_pace(100 * P, 0, P, true, 2));
    assert(!fuxi_present_pace(100 * P, 99 * P, 0, true, 2));
    assert(fuxi_present_pace(100 * P, 99 * P, P, true, 2));      // in flight: do not stage the next one
    assert(fuxi_present_pace(100 * P, 100 * P + 300, P, false, 2));
    assert(!fuxi_present_pace(101 * P, 100 * P + 300, P, false, 2));
    assert(!fuxi_present_pace(500 * P, 100 * P, P, false, 2));   // nothing shown for long: at once
    // reserve rules
    assert(!fuxi_present_reserve(0, 100 * P, 0, P));
    assert(!fuxi_present_reserve(100 * P - 1, 100 * P, 90 * P, P));
    assert(fuxi_present_reserve(100 * P + 1, 100 * P, 90 * P, P));
    assert(fuxi_present_reserve(200 * P, 100 * P, 90 * P, P));   // the vblank interrupt was off during the pause
    assert(!fuxi_present_reserve(100 * P + 1, 100 * P, 99 * P, P));
    // camera at rest
    uint64_t since = 0;
    assert(!fuxi_camera_rest(&since, 1000, 0, false, 200) && since == 0);
    assert(!fuxi_camera_rest(&since, 1000, 0, true, 200) && since == 1000);
    assert(!fuxi_camera_rest(&since, 1199, 0, true, 200));
    assert(fuxi_camera_rest(&since, 1200, 0, true, 200));
    assert(!fuxi_camera_rest(&since, 1300, 1290, true, 200));    // touched
    assert(!fuxi_camera_rest(&since, 1300, 1305, true, 200));    // input newer than `now`
    assert(fuxi_camera_rest(&since, 1490, 1290, true, 200));
    assert(!fuxi_camera_rest(&since, 1500, 0, false, 200) && since == 0);
    assert(!fuxi_camera_rest(&since, 1510, 0, true, 200));       // a new run starts anew
    // any other picture
    assert(fuxi_rest_div(true, 2, 1, 1000, 990, 400) == 2);
    assert(fuxi_rest_div(true, 1, 3, 1000, 0, 400) == 1);        // the camera's own divider counts while it is at rest
    assert(fuxi_rest_div(false, 2, 3, 1399, 1000, 400) == 1);
    assert(fuxi_rest_div(false, 2, 3, 1400, 1000, 400) == 3);
    assert(fuxi_rest_div(false, 2, 3, 1400, 1401, 400) == 1);    // input newer than `now`
    puts("present_hold_host: OK");
}
