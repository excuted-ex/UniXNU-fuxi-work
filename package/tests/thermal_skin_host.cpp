// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for package/ThermalSkin.h.
#include <cassert>
#include <cstdio>

#include "../ThermalSkin.h"

int main()
{
    // The weights add up to 885 per mille.
    assert(fuxi_skin_mc(40000, 40000, 40000, 40000, 40000) == 40000 * 885 / 1000 + 3268);
    assert(fuxi_skin_mc(0, 0, 10000, 0, 0) == 3268 - 760);
    assert(fuxi_skin_poll_ms(29999) == 10000u && fuxi_skin_poll_ms(30000) == 5000u && fuxi_skin_poll_ms(35000) == 1000u);

    assert(fuxi_skin_scene(0, 1) == FUXI_SKIN_SCENE_OFF && fuxi_skin_scene(1, 0) == FUXI_SKIN_SCENE_OFF);
    assert(fuxi_skin_scene(1, 1) == FUXI_SKIN_SCENE_CAMERA && fuxi_skin_scene(2, 1) == FUXI_SKIN_SCENE_CAMERA);
    assert(fuxi_skin_scene(2, 0) == FUXI_SKIN_SCENE_NORMAL);

    fuxi_skin_state st = {};
    uint32_t k[3];
    fuxi_skin_update(&st, 34999, FUXI_SKIN_SCENE_CAMERA, k);
    assert(k[0] == 0 && k[1] == 0 && k[2] == 0);
    fuxi_skin_update(&st, 44800, FUXI_SKIN_SCENE_CAMERA, k);
    assert(k[0] == 0 && k[1] == 1401600 && k[2] == 1478400);
    fuxi_skin_update(&st, 42000, FUXI_SKIN_SCENE_CAMERA, k);        // above clr of the 43 C row: it stays
    assert(k[1] == 1401600);
    fuxi_skin_update(&st, 40500, FUXI_SKIN_SCENE_CAMERA, k);        // back below 41 C, the 41 C row stays until 39 C
    assert(k[1] == 1536000 && k[2] == 1478400);
    fuxi_skin_update(&st, 60000, FUXI_SKIN_SCENE_CAMERA, k);
    assert(k[0] == 1113600 && k[1] == 614400 && k[2] == 729600);
    fuxi_skin_update(&st, 40500, FUXI_SKIN_SCENE_NORMAL, k);        // another scene starts without the old rows
    assert(k[0] == 0 && k[1] == 1920000 && k[2] == 1843200);
    fuxi_skin_update(&st, FUXI_SKIN_NONE, FUXI_SKIN_SCENE_NORMAL, k);
    assert(k[1] == 0 && k[2] == 0);
    fuxi_skin_update(&st, 60000, FUXI_SKIN_SCENE_OFF, k);
    assert(k[0] == 0 && k[1] == 0 && k[2] == 0);
    puts("thermal_skin_host: OK");
    return 0;
}
