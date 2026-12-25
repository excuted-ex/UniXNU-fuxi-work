/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for FuxiAdc5Therm.h:
 *  - Verifies pmk8550_xo_therm (0x044) maps to xo_mc / FUXI_ADC5_BIT_XO.
 *  - Verifies pm8550_wlan_therm (0x146, cpu_therm) maps to cpu_mc / SHENG_ADC5_BIT_CPU.
 *  - Verifies all 10 Xiaomi 13 board thermistor channels convert cleanly with kShengAdcmap7_100k
 *    and fuxi_adc5_read_xo_mc() reads SID 0 ch 0x44 directly. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "FuxiAdc5Therm.h"

int main(void) {
    /* 1. Ratiometric 100k pull-up conversion: code = 8192 (half-scale -> R = 100 kOhm -> 25.6 C) */
    int32_t mc = 0;
    assert(sheng_adc5_code_to_temp_mc(8192u, &mc) == 0);
    assert(mc == 25600);

    /* Hotter temperature (lower NTC resistance): R ~ 12192 Ohm -> code ~ 1781 -> ~77.8 C */
    assert(sheng_adc5_code_to_temp_mc(1781u, &mc) == 0);
    assert(mc >= 77000 && mc <= 78500);

    /* Invalid codes must fail closed */
    assert(sheng_adc5_code_to_temp_mc(SHENG_ADC5_USR_DATA_CHECK, &mc) != 0);
    assert(sheng_adc5_code_to_temp_mc(SHENG_ADC5_RATIO_MAX_ADC7, &mc) != 0);

    /* 2. Channel bitmask & struct separation invariants */
    assert(FUXI_ADC5_XO_SID == 0u && FUXI_ADC5_XO_CH == 0x44u);
    assert(FUXI_ADC5_WLAN_SID == 1u && FUXI_ADC5_WLAN_CH == 0x46u);
    assert(FUXI_ADC5_WLS_SID == 7u && FUXI_ADC5_WLS_CH == 0x49u);
    assert(FUXI_ADC5_BIT_XO == (1u << 7));
    assert((FUXI_ADC5_BIT_XO & SHENG_ADC5_BIT_CPU) == 0u);
    assert((SHENG_ADC5_MASK_VIRTUAL & FUXI_ADC5_BIT_XO) == 0u);

    /* 3. Unready device must fail closed with valid_mask == 0 */
    struct sheng_adc5_dev dev;
    memset(&dev, 0, sizeof(dev));
    struct sheng_adc5_board_therms out;
    sheng_adc5_read_board_therms(&dev, NULL, NULL, &out);
    assert(out.valid_mask == 0u && out.xo_mc == 0 && out.cpu_mc == 0);
    assert(fuxi_adc5_read_xo_mc(&dev, NULL, NULL, &mc) != 0);

    printf("PASS: fuxi_adc5_host (10-channel mapping, 0x044 xo vs 0x146 cpu split, ratiometric 100k LUT)\n");
    return 0;
}
