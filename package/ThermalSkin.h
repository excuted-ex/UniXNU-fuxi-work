/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The case temperature of the Xiaomi 13 and the CPU limits its stock software takes from it. Tables and formula are those of
 * UniXNU-fuxi night/camera-power-cpu (5cc7025, FuxiCpuDcvs.h), read from odm/etc/thermal-normal.conf and thermal-camera.conf of
 * OS2.0.203.0.VMCCNXM. Pure integer code without kernel dependencies. Host test: package/tests/thermal_skin_host.cpp. */
#ifndef THERMAL_SKIN_H
#define THERMAL_SKIN_H
#include <stdint.h>

#ifdef __APPLE__
#define FUXI_SKIN_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define FUXI_SKIN_RO_CONST
#endif

/* Frequency domains: 0 silver (CPU 0 to 2), 1 gold (CPU 3 to 6), 2 prime (CPU 7). */
enum { FUXI_SKIN_DOMAINS = 3 };
#define FUXI_SKIN_NONE INT32_MIN    /* THERMAL_NONE of ThermalProbe.h */

/* VIRTUAL-SENSOR0: a weighted sum of four board thermistors and the battery, per mille, plus a constant, in millidegrees Celsius.
 * pa_therm0 is AMUX_THM4 (0x147), quiet_therm AMUX_THM1 (0x144), charger_therm0 AMUX_THM6 (0x149), cpu_therm AMUX_THM3 (0x146).
 * The charge limits use another sum (ShengChargeThermal.h, `vskin=` in the log). */
static inline int32_t fuxi_skin_mc(int32_t pa0_mc, int32_t quiet_mc, int32_t charger0_mc, int32_t cpu_mc, int32_t battery_mc)
{
    const int64_t sum = 134ll * pa0_mc + 79ll * quiet_mc - 76ll * charger0_mc + 238ll * cpu_mc + 510ll * battery_mc;
    return (int32_t)(sum / 1000ll) + 3268;
}

/* NORMAL-MONITOR-SENSOR0: the polling interval. */
static inline uint32_t fuxi_skin_poll_ms(int32_t skin_mc)
{
    if (skin_mc == FUXI_SKIN_NONE || skin_mc >= 35000) return 1000u;
    return skin_mc >= 30000 ? 5000u : 10000u;
}

/* The highest frequency of a domain by case temperature. A row applies from trig on and until the temperature is back at clr; the
 * hottest applying row wins. */
struct fuxi_skin_step { int32_t trig_mc, clr_mc; uint32_t khz; };
static const struct fuxi_skin_step fuxi_skin_silver[] FUXI_SKIN_RO_CONST = { { 45000, 43000, 1459200 }, { 48000, 46000, 1113600 } };
static const struct fuxi_skin_step fuxi_skin_gold[] FUXI_SKIN_RO_CONST = {
    { 25000, 23000, 2592000 }, { 39000, 37000, 1920000 }, { 41000, 39000, 1651200 }, { 42000, 41000, 1286400 },
    { 43000, 42000, 1171200 }, { 45000, 44000, 1056000 }, { 46000, 45000, 940800 }, { 47000, 46000, 844800 },
    { 48000, 47000, 729600 }, { 50000, 48000, 614400 },
};
static const struct fuxi_skin_step fuxi_skin_prime[] FUXI_SKIN_RO_CONST = {
    { 25000, 23000, 2227200 }, { 39000, 37000, 1843200 }, { 41000, 39000, 1593600 }, { 42000, 41000, 1248000 },
    { 43000, 42000, 1132800 }, { 45000, 44000, 1132800 }, { 46000, 45000, 998400 }, { 47000, 46000, 864000 },
    { 48000, 47000, 729600 }, { 50000, 48000, 729600 },
};
/* The scene the stock framework selects for the camera app. */
static const struct fuxi_skin_step fuxi_skin_camera_silver[] FUXI_SKIN_RO_CONST = { { 48000, 46000, 1113600 } };
static const struct fuxi_skin_step fuxi_skin_camera_gold[] FUXI_SKIN_RO_CONST = {
    { 35000, 33000, 2323200 }, { 37000, 35000, 1920000 }, { 39000, 37000, 1651200 }, { 41000, 39000, 1536000 },
    { 43000, 41000, 1401600 }, { 45000, 43000, 1401600 }, { 47000, 45000, 1171200 }, { 48000, 47000, 614400 },
};
static const struct fuxi_skin_step fuxi_skin_camera_prime[] FUXI_SKIN_RO_CONST = {
    { 35000, 33000, 2342400 }, { 37000, 35000, 1977600 }, { 39000, 37000, 1843200 }, { 41000, 39000, 1478400 },
    { 43000, 41000, 1478400 }, { 45000, 43000, 1363200 }, { 47000, 45000, 1132800 }, { 48000, 47000, 729600 },
};
enum { FUXI_SKIN_SCENE_OFF = 0, FUXI_SKIN_SCENE_NORMAL = 1, FUXI_SKIN_SCENE_CAMERA = 2 };

struct fuxi_skin_state { uint16_t rows[FUXI_SKIN_DOMAINS]; uint8_t scene; };    /* applying rows, one bit each */

static inline uint32_t fuxi_skin_rows(uint16_t *rows, const struct fuxi_skin_step *steps, unsigned count, int32_t skin_mc)
{
    uint32_t khz = 0u;
    for (unsigned i = 0; i < count; ++i) {
        if (skin_mc >= steps[i].trig_mc) *rows |= (uint16_t)(1u << i);
        else if (skin_mc <= steps[i].clr_mc) *rows &= (uint16_t)~(1u << i);
        if (*rows & (1u << i)) khz = steps[i].khz;
    }
    return khz;
}
#define FUXI_SKIN_ROWS(rows, steps, mc) fuxi_skin_rows(rows, steps, (unsigned)(sizeof(steps) / sizeof((steps)[0])), mc)

/* kern.fuxi_skin: 0 = no limits, 1 = the camera scene while the camera is on, 2 = the normal scene as well. */
static inline unsigned fuxi_skin_scene(unsigned mode, int camera_on)
{
    if (mode == 0u) return FUXI_SKIN_SCENE_OFF;
    return camera_on ? FUXI_SKIN_SCENE_CAMERA : mode >= 2u ? FUXI_SKIN_SCENE_NORMAL : FUXI_SKIN_SCENE_OFF;
}

/* The frequency limits at a case temperature, 0 for none. Without a reading the limits are lifted. */
static inline void fuxi_skin_update(struct fuxi_skin_state *st, int32_t skin_mc, unsigned scene, uint32_t khz[FUXI_SKIN_DOMAINS])
{
    const int off = scene == FUXI_SKIN_SCENE_OFF || skin_mc == FUXI_SKIN_NONE;
    if (st->scene != scene || off)
        for (unsigned d = 0; d < FUXI_SKIN_DOMAINS; ++d) st->rows[d] = 0u;
    st->scene = (uint8_t)scene;
    const int cam = scene == FUXI_SKIN_SCENE_CAMERA;
    khz[0] = off ? 0u : cam ? FUXI_SKIN_ROWS(&st->rows[0], fuxi_skin_camera_silver, skin_mc) : FUXI_SKIN_ROWS(&st->rows[0], fuxi_skin_silver, skin_mc);
    khz[1] = off ? 0u : cam ? FUXI_SKIN_ROWS(&st->rows[1], fuxi_skin_camera_gold, skin_mc) : FUXI_SKIN_ROWS(&st->rows[1], fuxi_skin_gold, skin_mc);
    khz[2] = off ? 0u : cam ? FUXI_SKIN_ROWS(&st->rows[2], fuxi_skin_camera_prime, skin_mc) : FUXI_SKIN_ROWS(&st->rows[2], fuxi_skin_prime, skin_mc);
}
#endif
