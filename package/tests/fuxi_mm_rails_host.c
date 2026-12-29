/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan+UBSan unit test for package/FuxiMmRails.h shared MMCX/MXC/MM1 refcount state machine. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "FuxiMmRails.h"

int main(void) {
    /* 1. BCM command encoding and retained display rail mask constants. */
    assert(FUXI_MM_RAIL_DISPLAY_RETAINED == (FUXI_MM_RAIL_MMCX | FUXI_MM_RAIL_MXC));
    assert(FUXI_MM_RAIL_DISPLAY_RETAINED == 0x3u);
    assert(FUXI_MM_RAIL_ALL == 0x7u);
    assert(fuxi_mm_rail_bcm_cmd(1u) == 0x60000001u);
    assert(fuxi_mm_rail_bcm_cmd(2u) == 0x60000002u);
    assert(fuxi_mm_rail_bcm_cmd(0u) == 0x40000000u);

    /* 2. Client bit validation rejects 0, multi-bit masks, and unknown client bits. */
    FuxiMmRailState st = {0};
    assert(fuxi_mm_rail_plan_get(&st, 0u) == -1);
    assert(fuxi_mm_rail_plan_get(&st, FUXI_MM_CLIENT_MASK) == -1);
    assert(fuxi_mm_rail_plan_get(&st, 1u << 2) == -1);
    assert(fuxi_mm_rail_plan_put(&st, 0u) == -1);
    assert(fuxi_mm_rail_plan_put(&st, FUXI_MM_CLIENT_MASK) == -1);
    assert(fuxi_mm_rail_plan_put(NULL, FUXI_MM_CLIENT_VIDEO) == -1);

    /* 3. HW failure on 0 -> 1 leaves clients_mask == 0 so next get retries cleanly. */
    assert(fuxi_mm_rail_plan_get(&st, FUXI_MM_CLIENT_VIDEO) == 1);
    fuxi_mm_rail_commit_get(&st, FUXI_MM_CLIENT_VIDEO, 0);
    assert(st.clients_mask == 0u && st.active_mask == 0u && st.on_count == 0u && st.errors == 1u);

    /* 4. Video get (0 -> 1) raises all 3 MM rails (0x7); duplicate get is idempotent. */
    assert(fuxi_mm_rail_plan_get(&st, FUXI_MM_CLIENT_VIDEO) == 1);
    fuxi_mm_rail_commit_get(&st, FUXI_MM_CLIENT_VIDEO, 1);
    assert(st.clients_mask == FUXI_MM_CLIENT_VIDEO && st.active_mask == FUXI_MM_RAIL_ALL && st.on_count == 1u);
    assert(fuxi_mm_rail_plan_get(&st, FUXI_MM_CLIENT_VIDEO) == 0);
    assert(st.clients_mask == FUXI_MM_CLIENT_VIDEO && st.on_count == 1u);

    /* 5. Camera joins while Video holds rails -> no redundant HW send; both bits recorded. */
    assert(fuxi_mm_rail_plan_get(&st, FUXI_MM_CLIENT_CAMERA) == 0);
    assert(st.clients_mask == (FUXI_MM_CLIENT_CAMERA | FUXI_MM_CLIENT_VIDEO));
    assert(st.active_mask == FUXI_MM_RAIL_ALL && st.on_count == 1u);

    /* 6. Video autosuspends while Camera still active -> rails STAY ON (active_mask == 0x7). */
    assert(fuxi_mm_rail_plan_put(&st, FUXI_MM_CLIENT_VIDEO) == 0);
    assert(st.clients_mask == FUXI_MM_CLIENT_CAMERA && st.active_mask == FUXI_MM_RAIL_ALL && st.off_count == 0u);
    /* Duplicate Video put is a safe no-op. */
    assert(fuxi_mm_rail_plan_put(&st, FUXI_MM_CLIENT_VIDEO) == 0);

    /* 7. Camera goes idle (last client 1 -> 0) -> drops only MM1; MMCX/MXC stay retained (0x3). */
    assert(fuxi_mm_rail_plan_put(&st, FUXI_MM_CLIENT_CAMERA) == 1);
    fuxi_mm_rail_commit_put(&st, FUXI_MM_CLIENT_CAMERA, 1);
    assert(st.clients_mask == 0u && st.active_mask == FUXI_MM_RAIL_DISPLAY_RETAINED && st.off_count == 1u);
    assert(fuxi_mm_rail_plan_put(&st, FUXI_MM_CLIENT_CAMERA) == 0);

    /* 8. Subsequent 0 -> 1 re-plans HW ON and restores active_mask == 0x7; failed put leaves
     *    active_mask unchanged and increments errors; successful put retains 0x3. */
    assert(fuxi_mm_rail_plan_get(&st, FUXI_MM_CLIENT_VIDEO) == 1);
    fuxi_mm_rail_commit_get(&st, FUXI_MM_CLIENT_VIDEO, 1);
    assert(st.clients_mask == FUXI_MM_CLIENT_VIDEO && st.active_mask == FUXI_MM_RAIL_ALL && st.on_count == 2u);
    assert(fuxi_mm_rail_plan_put(&st, FUXI_MM_CLIENT_VIDEO) == 1);
    fuxi_mm_rail_commit_put(&st, FUXI_MM_CLIENT_VIDEO, 0);
    assert(st.clients_mask == 0u && st.active_mask == FUXI_MM_RAIL_ALL &&
           st.off_count == 1u && st.errors == 2u);

    /* 9. Video-only lifecycle after failed put: get -> put drops only MM1 back to 0x3. */
    assert(fuxi_mm_rail_plan_get(&st, FUXI_MM_CLIENT_VIDEO) == 1);
    fuxi_mm_rail_commit_get(&st, FUXI_MM_CLIENT_VIDEO, 1);
    assert(st.clients_mask == FUXI_MM_CLIENT_VIDEO && st.active_mask == FUXI_MM_RAIL_ALL && st.on_count == 3u);
    assert(fuxi_mm_rail_plan_put(&st, FUXI_MM_CLIENT_VIDEO) == 1);
    fuxi_mm_rail_commit_put(&st, FUXI_MM_CLIENT_VIDEO, 1);
    assert(st.clients_mask == 0u && st.active_mask == FUXI_MM_RAIL_DISPLAY_RETAINED && st.off_count == 2u);

    /* 10. MDP clock from DISP_CC: 19.2 MHz * (L + ALPHA / 65536), divided by (hid + 1) / 2. Values per dispcc-sm8550.c. */
    FuxiMmDispClock c = {0u, 0x105u, 0xdu, 0x6492u}; /* the vendor's pll0 configuration: 257.142 MHz / 3 */
    assert(fuxi_mm_disp_pll_khz(&c) == 257142u && fuxi_mm_disp_mdp_khz(&c) == 85714u);
    assert(fuxi_mm_display_level(&c) == FUXI_MM_LEVEL_SVS);
    c.pll_l = 50u; c.pll_alpha = 0xc800u;            /* 975 MHz / 3 = 325 MHz */
    assert(fuxi_mm_disp_mdp_khz(&c) == 325000u && fuxi_mm_display_level(&c) == FUXI_MM_LEVEL_SVS);
    c.pll_l = 58u; c.pll_alpha = 0x9800u;            /* 1125 MHz / 3 = 375 MHz */
    assert(fuxi_mm_disp_mdp_khz(&c) == 375000u && fuxi_mm_display_level(&c) == FUXI_MM_LEVEL_SVS_L1);
    c.cfg = 0x107u;                                  /* the same PLL / 4: a slow clock, but the PLL still needs SVS_L1 */
    assert(fuxi_mm_disp_mdp_khz(&c) == 281250u && fuxi_mm_display_level(&c) == FUXI_MM_LEVEL_SVS_L1);
    c.cfg = 0x105u; c.pll_l = 80u; c.pll_alpha = 0x5000u; /* 1542 MHz / 3 = 514 MHz */
    assert(fuxi_mm_disp_mdp_khz(&c) == 514000u && fuxi_mm_display_level(&c) == FUXI_MM_LEVEL_NOM);
    /* Anything not understood keeps NOM: another source, XO, a pending change, no divider, registers that read 0 or all ones. */
    const FuxiMmDispClock odd[] = {{0u, 0x405u, 50u, 0u}, {0u, 0x005u, 50u, 0u}, {1u, 0x105u, 50u, 0u}, {0u, 0x100u, 30u, 0u},
                                   {0u, 0u, 0u, 0u}, {~0u, ~0u, ~0u, ~0u}, {0u, 0x105u, 0u, 0u}};
    for (unsigned i = 0; i < sizeof(odd) / sizeof(odd[0]); ++i) assert(fuxi_mm_display_level(&odd[i]) == FUXI_MM_LEVEL_NOM);

    /* 11. MXC never goes below SVS_L1; a level by hand never below the display's. */
    assert(fuxi_mm_mxc_level(FUXI_MM_LEVEL_SVS) == FUXI_MM_LEVEL_SVS_L1);
    assert(fuxi_mm_mxc_level(FUXI_MM_LEVEL_SVS_L1) == FUXI_MM_LEVEL_SVS_L1);
    assert(fuxi_mm_mxc_level(FUXI_MM_LEVEL_NOM) == FUXI_MM_LEVEL_NOM);
    assert(fuxi_mm_test_level_valid(128u, 128u) && fuxi_mm_test_level_valid(256u, 192u));
    assert(!fuxi_mm_test_level_valid(128u, 192u) && !fuxi_mm_test_level_valid(64u, 0u) && !fuxi_mm_test_level_valid(384u, 128u));

    printf("PASS: fuxi_mm_rails_host (BCM encoding, refcount 0->1->2->1->0, display-retained 0x3, idempotency, error retry)\n");
    return 0;
}
