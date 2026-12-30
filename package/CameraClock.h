/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CPU speeds while the camera is on, by the stock software's rule instead of the UI floors (kern.fuxi_cpu_camera).
 * The rule is the "walt" governor as in UniXNU-fuxi night/cpu-sched (6809ce6, FuxiCpuDcvs.h, from Xiaomi_Kernel_OpenSource fuxi-t-oss
 * kernel/sched/walt/cpufreq_walt.c): 1.25 times the demand, at least hispeed_freq for a CPU that is busy for nearly the whole window.
 * The settings are read from the phone's stock software: vendor/bin/init.kernel.post_boot-kalama.sh (minimum, hispeed), and
 * vendor/etc/powerhint.xml: camera preview 0x1340 (silver hispeed load 99), camera open 0x1337 (every CPU at the top for a moment).
 * Setting 2 adds the stock software's hints for a burst (vendor/etc/powerhint.xml): camera open 0x1337 (minimum of every cluster = its
 * top) while the camera opens, and 0x1345 "camera SAT ZOOM" (minimum of the gold cluster 2189 MHz) while it changes the lens.
 * Pure integer code. Host test: package/tests/camera_clock_host.c. */
#ifndef CAMERA_CLOCK_H
#define CAMERA_CLOCK_H
#include <stdint.h>

/* Frequency domains: 0 silver (CPU 0 to 2), 1 gold (CPU 3 to 6), 2 prime (CPU 7). */
enum { FUXI_CAMCLK_HIST = 5, FUXI_CAMCLK_CPUS = 8 };
#define FUXI_CAMCLK_OPEN_NS 3000000000ull       /* the old rule applies this long after the camera comes on */
#define FUXI_CAMCLK_DOWN_NS 16000000ull         /* the stock governor goes down at once, with windows of 8 to 16 ms */

#define FUXI_CAMCLK_LENS_NS 2000000000ull       /* a lens change took 0.6 to 1.5 s in the logs of latch78 to latch85 */
#define FUXI_CAMCLK_LENS_KHZ 2188800u           /* gold */

struct fuxi_camclk { uint32_t khz[FUXI_CAMCLK_CPUS][FUXI_CAMCLK_HIST]; uint8_t at; uint64_t on_ns, lens_ns; uint32_t lens_seen; };

/* One window. Returns 1 when the camera rule applies. ran_khz: each domain's frequency in the window; busy_pm: each CPU's busy share. */
static inline int fuxi_camclk_step(struct fuxi_camclk *s, int enabled, int camera_on, uint64_t ns, const uint32_t ran_khz[3],
                                   const uint32_t busy_pm[FUXI_CAMCLK_CPUS])
{
    if (!enabled || !camera_on) { s->on_ns = 0; s->lens_ns = 0; return 0; }
    s->on_ns += ns;
    for (unsigned c = 0; c < FUXI_CAMCLK_CPUS; ++c)
        s->khz[c][s->at] = (uint32_t)((uint64_t)ran_khz[c < 3u ? 0 : c < 7u ? 1 : 2] * busy_pm[c] / 1000u);
    s->at = (uint8_t)((s->at + 1u) % FUXI_CAMCLK_HIST);
    return s->on_ns >= FUXI_CAMCLK_OPEN_NS;
}

/* After fuxi_camclk_step, with the number of lens changes so far. Returns 1 while a change goes on. */
static inline int fuxi_camclk_lens(struct fuxi_camclk *s, uint32_t events, uint64_t ns)
{
    if (events != s->lens_seen) { s->lens_seen = events; s->lens_ns = s->on_ns ? FUXI_CAMCLK_LENS_NS : 0; }
    else s->lens_ns = s->lens_ns > ns ? s->lens_ns - ns : 0;
    return s->lens_ns != 0;
}

/* Setting 2: the least frequency of a domain during a burst, 0 = none. The thermal limits come after it. */
static inline uint32_t fuxi_camclk_burst_khz(const struct fuxi_camclk *s, unsigned mode, unsigned domain)
{
    if (mode < 2u || !s->on_ns) return 0;
    if (s->on_ns < FUXI_CAMCLK_OPEN_NS) return UINT32_MAX;
    return s->lens_ns && domain == 1 ? FUXI_CAMCLK_LENS_KHZ : 0;
}

/* The frequency the domain needs: demand is the larger of a CPU's last window and the mean of its last five. */
static inline uint32_t fuxi_camclk_khz(const struct fuxi_camclk *s, unsigned domain, const uint32_t busy_pm[FUXI_CAMCLK_CPUS], int touch)
{
    const unsigned first = domain == 0 ? 0 : domain == 1 ? 3 : 7, end = domain == 0 ? 3 : domain == 1 ? 7 : 8;
    const unsigned last = (s->at + FUXI_CAMCLK_HIST - 1u) % FUXI_CAMCLK_HIST;
    const uint32_t hispeed = domain == 0 ? 1267200 : domain == 1 ? 1555200 : 1728000, load = domain == 0 ? 990 : 900;
    uint32_t want = domain == 0 ? 600000 : domain == 1 ? 537600 : 748800;       /* silver: the minimum at 120 Hz, perfboostsconfig 0x1094 */
    if (touch && want < (domain == 0 ? 1228800u : 1000000u)) want = domain == 0 ? 1228800 : 1000000;    /* input_boost, scroll hint 0x1080 */
    for (unsigned c = first; c < end; ++c) {
        uint64_t sum = 0;
        for (unsigned i = 0; i < FUXI_CAMCLK_HIST; ++i) sum += s->khz[c][i];
        const uint32_t mean = (uint32_t)(sum / FUXI_CAMCLK_HIST), recent = s->khz[c][last], demand = mean > recent ? mean : recent;
        uint32_t khz = demand + demand / 4u;
        if (busy_pm[c] >= load && khz < hispeed) khz = hispeed;
        if (khz > want) want = khz;
    }
    return want;
}
#endif
