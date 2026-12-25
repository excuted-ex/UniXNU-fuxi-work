/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan+UBSan unit test for FuxiHidThermal V57AP thermalmonitord HID helpers. */
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "FuxiHidThermal.h"

int main(void)
{
	/* 1. V57AP-Info.plist sensor metadata */
	const FuxiHidThermalSpec *s0 = fuxi_hid_thermal_spec(0u);
	const FuxiHidThermalSpec *s1 = fuxi_hid_thermal_spec(1u);
	assert(s0 && strcmp(s0->product, "Tarc") == 0 && s0->location_id == 0x54617263u);
	assert(s1 && strcmp(s1->product, "NAND CH0 temp") == 0 && s1->location_id == 0x544e306eu);
	assert(fuxi_hid_thermal_spec(2u) == NULL);

	/* 2. Q16.16 fixed-point conversion and clamping */
	assert(fuxi_hid_thermal_mc_to_fixed(0) == 0);
	assert(fuxi_hid_thermal_mc_to_fixed(35000) == 35 * 65536);
	assert(fuxi_hid_thermal_mc_to_fixed(35600) == (int32_t)((35600LL * 65536LL) / 1000LL));
	assert(fuxi_hid_thermal_mc_to_fixed(-10000) == -10 * 65536);
	assert(fuxi_hid_thermal_mc_to_fixed(-999999) == -40 * 65536);
	assert(fuxi_hid_thermal_mc_to_fixed(999999) == 150 * 65536);

	/* 3. Sensor selection + fallback to AOSS TSENS */
	assert(fuxi_hid_thermal_select_mc(0u, 36200, 41000, 44000, INT32_MIN) == 36200);
	assert(fuxi_hid_thermal_select_mc(0u, INT32_MIN, 41000, 44000, INT32_MIN) == 44000);
	assert(fuxi_hid_thermal_select_mc(1u, 36200, 41000, 44000, INT32_MIN) == 41000);
	assert(fuxi_hid_thermal_select_mc(1u, 36200, INT32_MIN, 44000, INT32_MIN) == 44000);
	assert(fuxi_hid_thermal_select_mc(0u, INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN) == INT32_MIN);

	/* 4. copyMatchingEvent acceptance */
	assert(fuxi_hid_thermal_matching_accepts(0, 0u) == 1);
	assert(fuxi_hid_thermal_matching_accepts(1, FUXI_HID_EVENT_TYPE_TEMPERATURE) == 1);
	assert(fuxi_hid_thermal_matching_accepts(1, 12u) == 0);

	printf("PASS: fuxi_hid_thermal_host (V57AP Tarc/TN0n + Q16.16 + fallback + matching)\n");
	return 0;
}
