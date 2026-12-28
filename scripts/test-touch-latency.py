#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host test of package/TouchLatency.h."""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''
#include <assert.h>
#include <stdio.h>
#include "TouchLatency.h"
typedef struct { uint64_t req, latch; } F;
static void at(const void *c, uint32_t i, uint64_t *r, uint64_t *l) { *r = ((const F *)c)[i].req; *l = ((const F *)c)[i].latch; }
#define T(us, flags) ((uint64_t)(us) << 3 | (flags))
int main(void) {
    FuxiTouchLag o;
    // One finger, a report every 8 ms, a frame requested 2 ms after each report and latched 8 ms later.
    uint64_t t[20]; F f[20];
    for (uint64_t i = 0; i < 20; ++i) {
        t[i] = T(100000 + i * 8000, i == 0 ? FUXI_TOUCH_DOWN : i == 19 ? FUXI_TOUCH_UP : 0);
        f[i] = (F){102000 + i * 8000, 110000 + i * 8000};
    }
    fuxi_touch_lag(t, 20, 20, at, f, &o);
    assert(o.taps == 1 && o.tapNoFrame == 0 && o.tapSumUs == 10000 && o.tapMaxUs == 10000);
    assert(o.frames == 18 && o.ageMaxUs == 10000 && o.ageHist[0] == 18);
    assert(o.one == 17 && !o.noNew && !o.many && !o.stalls && o.stallMaxUs == 8000);
    // Every fourth frame only: each carries four positions and follows a 32 ms gap.
    F slow[5];
    for (int i = 0; i < 5; ++i) slow[i] = f[i * 4];
    fuxi_touch_lag(t, 20, 5, at, slow, &o);
    assert(o.frames == 4 && o.many == 3 && !o.one && o.stalls == 3 && o.stallMaxUs == 32000);
    // Two frames after one report: the second has nothing new, and its position is older.
    const uint64_t u[2] = {T(1000, FUXI_TOUCH_DOWN), T(9000, 0)};
    const F g[2] = {{10000, 18000}, {18000, 26000}};
    fuxi_touch_lag(u, 2, 2, at, g, &o);
    assert(o.frames == 2 && o.noNew == 1 && o.ageMaxUs == 17000 && o.ageHist[2] == 1);
    assert(o.taps == 1 && o.tapMaxUs == 17000);
    // A frame requested before the tap does not answer it; a frame after more than 500 ms is not its answer either.
    const F h[2] = {{900, 5000}, {700000, 708000}};
    fuxi_touch_lag(u, 2, 2, at, h, &o);
    assert(o.taps == 1 && o.tapNoFrame == 1 && !o.tapMaxUs && !o.frames);
    // Repeats of a resting finger are not motion; frames without a request time are skipped; empty input.
    const uint64_t r[3] = {T(1000, FUXI_TOUCH_DOWN), T(16000, FUXI_TOUCH_REPEAT), T(31000, FUXI_TOUCH_REPEAT)};
    const F k[2] = {{0, 20000}, {32000, 40000}};
    fuxi_touch_lag(r, 3, 2, at, k, &o);
    assert(o.taps == 1 && o.tapMaxUs == 39000 && !o.frames);
    fuxi_touch_lag(r, 0, 0, at, k, &o);
    assert(!o.taps && !o.frames);
    puts("touch latency: ok");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / 'test.c'
    src.write_text(SOURCE)
    for cc, lang in (('clang', 'c'), ('clang++', 'c++')):
        if not shutil.which(cc):
            raise SystemExit(f'{cc} is required')
        flags = ['-x', lang, '-Wall', '-Wextra', '-Werror', '-Wno-c99-extensions', '-g', '-fsanitize=address,undefined', '-I', ROOT / 'package']
        subprocess.run([cc, *flags, src, '-o', Path(tmp) / 'test'], check=True)
        subprocess.run([Path(tmp) / 'test'], check=True)
