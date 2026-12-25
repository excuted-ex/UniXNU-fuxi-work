/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan/UBSan unit test for ShengBattmgr.c snapshot, single-cell BP4G SoC,
 * Mac USB SDP charging, BmCharge mAh unit guard, prop 11 thermal_fcc_ua ceiling,
 * 50W Qi wireless charging (BC_WLS_STATUS_GET 0x34 + XM_PROP_WLSCHARGE_CONTROL_LIMIT 0x47),
 * MaximumCapacityPercent, and AppleSmartBattery AdapterDetails descriptions.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ShengBattmgr.h"

static void
put32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint32_t
get32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

typedef struct {
	int status;
	int cap_centi;
	int uv;
	int ua_discharge_pos;
	int temp_centi;
	int chg_counter_mah;
	int fg1_rem_mah;
	int fg1_full_mah;
	int usb_online;
	int usb_type;
	int usb_uv;
	int usb_ua;
	int wls_online;
	int wls_uv;
	int wls_ua;
	int wls_max_ua;
	int full_uah;
	int design_uah;
	int cycles;
	int power_max_w;
	int pd_verified;
	int thermal_fcc_ceiling_ua;
} CycleSpec;

static void
feed_cycle_spec(ShengBattmgr *bm, const CycleSpec *c)
{
	sheng_battmgr_refresh(bm, 1);
	for (unsigned step = 0; step < 96; ++step) {
		uint8_t req[SHENG_BATTMGR_REQUEST_BYTES];
		uint32_t n = sheng_battmgr_next(bm, req);
		if (!n) break;
		uint32_t op = get32_le(req + 8);
		uint32_t prop = get32_le(req + 16);
		int32_t val = 0;
		/* Verify forbidden dual-cell/dock properties are NEVER requested on single-cell Xiaomi 13 */
		if (op == SHENG_BATTMGR_OP_BOARD_GET) {
			assert(prop != 0xa5u && prop != 0xa6u && prop != 0xa7u && prop != 0xe4u);
		}
		if (op == SHENG_BATTMGR_OP_BOARD_SET) {
			assert(prop != 0xe4u);
		}
		if (op == SHENG_BATTMGR_OP_BATTERY_GET) {
			switch (prop) {
			case 0:  val = c->status; break;
			case 2:  val = 1; break;
			case 4:  val = c->cap_centi; break;
			case 7:  val = c->uv; break;
			case 9:  val = c->ua_discharge_pos; break;
			case 11: val = c->thermal_fcc_ceiling_ua; break;
			case 13: val = c->temp_centi; break;
			case 15: val = c->chg_counter_mah; break;
			case 16: val = c->cycles; break;
			case 17: val = c->design_uah; break;
			case 18: val = c->full_uah; break;
			case 20: val = 2400; break; /* 40 min to full */
			case 21: val = 18000; break; /* 300 min to empty */
			default: val = 0; break;
			}
		} else if (op == SHENG_BATTMGR_OP_USB_GET) {
			switch (prop) {
			case 0: val = c->usb_online; break;
			case 1: val = c->usb_uv; break;
			case 3: val = c->usb_ua; break;
			case 4: val = c->usb_ua; break;
			case 5: val = 500000; break;
			case 6: val = c->usb_type; break;
			case 7: val = c->usb_type; break;
			default: val = 0; break;
			}
		} else if (op == SHENG_BATTMGR_OP_WLS_GET) {
			switch (prop) {
			case 0: val = c->wls_online; break;
			case 1: val = c->wls_uv; break;
			case 3: val = c->wls_ua; break;
			case 4: val = c->wls_max_ua; break;
			default: val = 0; break;
			}
		} else if (op == SHENG_BATTMGR_OP_BOARD_GET) {
			switch (prop) {
			case 0x07: val = c->usb_type; break;
			case 0x18: val = c->pd_verified; break;
			case 0x33: val = c->power_max_w; break;
			case 0x8a: val = c->fg1_rem_mah; break;
			case 0x8b: val = c->fg1_full_mah; break;
			default: val = 0; break;
			}
		}
		uint8_t rsp[24];
		put32_le(rsp + 0, SHENG_BATTMGR_OWNER);
		put32_le(rsp + 4, SHENG_BATTMGR_TYPE_REQUEST);
		put32_le(rsp + 8, op);
		put32_le(rsp + 12, prop);
		put32_le(rsp + 16, (uint32_t)val);
		put32_le(rsp + 20, 0);
		int r = sheng_battmgr_receive(bm, rsp, sizeof(rsp));
		if (r == BmCycleDone) break;
	}
}

int
main(void)
{
	/* 1. MaximumCapacityPercent rounding & clamping */
	assert(sheng_battmgr_max_capacity_percent(0, 4500) == 0);
	assert(sheng_battmgr_max_capacity_percent(2940, 0) == 0);
	assert(sheng_battmgr_max_capacity_percent(-10, 4500) == 0);
	assert(sheng_battmgr_max_capacity_percent(2940, 4500) == 65);
	assert(sheng_battmgr_max_capacity_percent(3483, 4500) == 77);
	assert(sheng_battmgr_max_capacity_percent(4500, 4500) == 100);
	assert(sheng_battmgr_max_capacity_percent(4700, 4500) == 100);
	assert(sheng_battmgr_max_capacity_percent(1, 4500) == 1);

	/* 2. AdapterDetails.Description & AdapterPowerTier mapping */
	assert(strcmp(sheng_battmgr_adapter_description(0xe000400bu), "wireless charger") == 0);
	assert(strcmp(sheng_battmgr_adapter_description(0xe000400au), "pd charger") == 0);
	assert(strcmp(sheng_battmgr_adapter_description(0xe0004004u), "usb charger") == 0);
	assert(strcmp(sheng_battmgr_adapter_description(0xe0004009u), "usb charger") == 0);
	assert(strcmp(sheng_battmgr_adapter_description(0xe0004000u), "usb host") == 0);
	assert(strcmp(sheng_battmgr_adapter_description(0xe0004005u), "usb host") == 0);
	assert(strcmp(sheng_battmgr_adapter_description(0xe0004007u), "unknown") == 0);
	assert(sheng_battmgr_adapter_power_tier(-5) == 0u);
	assert(sheng_battmgr_adapter_power_tier(0) == 0u);
	assert(sheng_battmgr_adapter_power_tier(1) == 1u);
	assert(sheng_battmgr_adapter_power_tier(6) == 1u);
	assert(sheng_battmgr_adapter_power_tier(7) == 1u);
	assert(sheng_battmgr_adapter_power_tier(8) == 2u);
	assert(sheng_battmgr_adapter_power_tier(67) == 2u);

	/* 3. Single-cell BP4G MiPPS 67W charging snapshot (no 50% halving, mAh unit preserved, prop 11 ceiling) */
	ShengBattmgr bm;
	ShengBatterySnapshot s;
	sheng_battmgr_init(&bm);
	assert(bm.sdp_limit_ua == 500000u);

	CycleSpec mipps = {
		.status = 1, .cap_centi = 8400, .uv = 4210000, .ua_discharge_pos = -3200000,
		.temp_centi = 2820, .chg_counter_mah = 3354, .fg1_rem_mah = 3354, .fg1_full_mah = 3990,
		.usb_online = 1, .usb_type = 8, .usb_uv = 11000000, .usb_ua = 6100000,
		.wls_online = 0, .wls_uv = -1000, .wls_ua = -1000, .wls_max_ua = -1000,
		.full_uah = 3990000, .design_uah = 4500000, .cycles = 420,
		.power_max_w = 67, .pd_verified = 1, .thermal_fcc_ceiling_ua = 10000000,
	};
	feed_cycle_spec(&bm, &mipps);
	sheng_battmgr_snapshot(&bm, &s);
	assert(s.present == 1);
	assert(s.external == 1 && s.usb_online == 1 && s.wireless == 0 && s.external_known == 1);
	assert(s.charging == 1 && s.fully_charged == 0);
	assert(s.percent == 84);
	assert(s.raw_mah == 3354);
	assert(s.voltage_mv == 4210 && s.current_ma == 3200);
	assert(s.full_mah == 3990 && s.design_mah == 4500 && s.cycles == 420);
	assert(s.adapter_family == 0xe000400au && s.adapter_watts == 67);
	assert(s.time_to_full_min == 40);
	/* Prop 11 is thermal_fcc_ua (10 A), NOT level count: level max stays 15, FCC clamps to 10 A */
	assert(sheng_battmgr_thermal_level_max(&bm) == 15u);
	sheng_battmgr_set_fcc_ua(&bm, 12200000u);
	assert(bm.fcc_wanted == 10000000u);

	/* 4. Mac USB 2.0 SDP charging with net system draw (current_ma = -180 mA): MUST still show charging=1 */
	CycleSpec mac_sdp = {
		.status = 1, .cap_centi = 7200, .uv = 4080000, .ua_discharge_pos = 180000,
		.temp_centi = 3000, .chg_counter_mah = 2870, .fg1_rem_mah = 0, .fg1_full_mah = 0,
		.usb_online = 1, .usb_type = 1, .usb_uv = 5000000, .usb_ua = 500000,
		.wls_online = 0, .wls_uv = -1000, .wls_ua = -1000, .wls_max_ua = -1000,
		.full_uah = 3990000, .design_uah = 4500000, .cycles = 420,
		.power_max_w = 0, .pd_verified = 0, .thermal_fcc_ceiling_ua = 12200000,
	};
	feed_cycle_spec(&bm, &mac_sdp);
	sheng_battmgr_snapshot(&bm, &s);
	assert(s.external == 1 && s.usb_online == 1 && s.wireless == 0);
	assert(s.charging == 1 && s.current_ma == -180);
	assert(s.percent == 72 && s.raw_mah == 2870); /* BmCharge mAh unit preserved */
	assert(s.adapter_family == 0xe0004000u);

	/* 5. 50W Qi wireless charging (IDT P9418, USB offline, -1000 sentinel guard, XM_PROP_WLSCHARGE_CONTROL_LIMIT 0x47) */
	CycleSpec qi_50w = {
		.status = 1, .cap_centi = 6100, .uv = 4010000, .ua_discharge_pos = -2100000,
		.temp_centi = 3400, .chg_counter_mah = 2430, .fg1_rem_mah = 2430, .fg1_full_mah = 3990,
		.usb_online = 0, .usb_type = 0, .usb_uv = 0, .usb_ua = 0,
		.wls_online = 1, .wls_uv = 19500000, .wls_ua = 2500000, .wls_max_ua = 2500000,
		.full_uah = 3990000, .design_uah = 4500000, .cycles = 420,
		.power_max_w = 50, .pd_verified = 0, .thermal_fcc_ceiling_ua = 12200000,
	};
	feed_cycle_spec(&bm, &qi_50w);
	sheng_battmgr_snapshot(&bm, &s);
	assert(s.external == 1 && s.usb_online == 0 && s.wireless == 1 && s.charging == 1);
	assert(s.adapter_family == 0xe000400bu && s.adapter_mv == 19500 && s.adapter_ma == 2500 && s.adapter_watts == 49);
	assert(strcmp(sheng_battmgr_adapter_description(s.adapter_family), "wireless charger") == 0);

	/* Verify wireless thermal level write sends OP_BOARD_SET (0x51) prop 0x47 */
	sheng_battmgr_set_wls_thermal_level(&bm, 7);
	uint8_t wreq[SHENG_BATTMGR_REQUEST_BYTES];
	assert(sheng_battmgr_next(&bm, wreq) == SHENG_BATTMGR_REQUEST_BYTES);
	assert(get32_le(wreq + 8) == SHENG_BATTMGR_OP_BOARD_SET);
	assert(get32_le(wreq + 16) == SHENG_BATTMGR_WLS_THERMAL_LEVEL);
	assert(get32_le(wreq + 20) == 7u);
	uint8_t wrsp[24];
	put32_le(wrsp + 0, SHENG_BATTMGR_OWNER);
	put32_le(wrsp + 4, SHENG_BATTMGR_TYPE_REQUEST);
	put32_le(wrsp + 8, SHENG_BATTMGR_OP_BOARD_SET);
	put32_le(wrsp + 12, SHENG_BATTMGR_WLS_THERMAL_LEVEL);
	put32_le(wrsp + 16, 7u);
	put32_le(wrsp + 20, 0u);
	assert(sheng_battmgr_receive(&bm, wrsp, sizeof(wrsp)) == BmAnswer);
	assert(bm.wls_thermal_acked == 7 && bm.wls_thermal_sets == 1);

	/* 6. Unplugged discharging snapshot + Qi -1000 sentinel stays 0 */
	CycleSpec unplugged = {
		.status = 2, .cap_centi = 1800, .uv = 3680000, .ua_discharge_pos = 950000,
		.temp_centi = 2950, .chg_counter_mah = 720, .fg1_rem_mah = 720, .fg1_full_mah = 3990,
		.usb_online = 0, .usb_type = 0, .usb_uv = 0, .usb_ua = 0,
		.wls_online = 0, .wls_uv = -1000, .wls_ua = -1000, .wls_max_ua = -1000,
		.full_uah = 3990000, .design_uah = 4500000, .cycles = 420,
		.power_max_w = 0, .pd_verified = 0, .thermal_fcc_ceiling_ua = 12200000,
	};
	feed_cycle_spec(&bm, &unplugged);
	sheng_battmgr_snapshot(&bm, &s);
	assert(s.external == 0 && s.usb_online == 0 && s.wireless == 0 && s.charging == 0);
	assert(s.percent == 18 && s.critical == 0 && s.current_ma == -950);
	assert(s.adapter_family == 0 && s.adapter_mv == 0 && s.adapter_ma == 0 && s.adapter_watts == 0);
	assert(s.time_to_empty_min == 300);

	/* 7. AdapterDetails nominal voltage snapping (eliminates mV ADC jitter poweradapter storm) */
	assert(sheng_battmgr_adapter_nominal_mv(-1000) == 0);
	assert(sheng_battmgr_adapter_nominal_mv(0) == 0);
	assert(sheng_battmgr_adapter_nominal_mv(5100) == 5000);
	assert(sheng_battmgr_adapter_nominal_mv(5111) == 5000);
	assert(sheng_battmgr_adapter_nominal_mv(5126) == 5000);
	assert(sheng_battmgr_adapter_nominal_mv(4400) == 5000);
	assert(sheng_battmgr_adapter_nominal_mv(5600) == 5000);
	assert(sheng_battmgr_adapter_nominal_mv(9050) == 9000);
	assert(sheng_battmgr_adapter_nominal_mv(11920) == 12000);
	assert(sheng_battmgr_adapter_nominal_mv(15100) == 15000);
	assert(sheng_battmgr_adapter_nominal_mv(19500) == 20000);
	assert(sheng_battmgr_adapter_nominal_mv(10980) == 11000);

	/* 8. Status notification gating (suppress unchanged jitter ticks < 30s; immediate on real change; 30s heartbeat) */
	const ShengBatteryStatusKey base = {
		.percent = 100, .external = 1, .charging = 0, .fully_charged = 1,
		.charge_inhibited = 0, .warn = 0, .critical = 0, .health_good = 1,
		.adapter_family = 0xe0004000u, .adapter_watts = 3,
		.adapter_nom_mv = sheng_battmgr_adapter_nominal_mv(5111), .adapter_ma = 500,
		.ac_pending_drop = 0,
	};
	/* First publish always notifies */
	assert(sheng_battmgr_should_notify_status(NULL, &base, 0, 1000u, 0u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	assert(sheng_battmgr_should_notify_status(&base, &base, 0, 1000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	/* Jitter-only ticks (5100 <-> 5111 <-> 5126 mV -> 5000 mV) suppressed below 30s heartbeat */
	ShengBatteryStatusKey jitter = base;
	jitter.adapter_nom_mv = sheng_battmgr_adapter_nominal_mv(5126);
	assert(sheng_battmgr_should_notify_status(&base, &jitter, 1, 3070u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 0);
	assert(sheng_battmgr_should_notify_status(&base, &jitter, 1, 30999u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 0);
	/* Non-monotonic timestamp safety (now < last) does not falsely trigger */
	assert(sheng_battmgr_should_notify_status(&base, &jitter, 1, 500u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 0);
	/* 30s heartbeat fires cleanly */
	assert(sheng_battmgr_should_notify_status(&base, &jitter, 1, 31000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	/* Real state changes (percent, charging, external, adapter) trigger immediately */
	ShengBatteryStatusKey changed = base;
	changed.percent = 99;
	assert(sheng_battmgr_should_notify_status(&base, &changed, 1, 2000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	changed = base; changed.charging = 1;
	assert(sheng_battmgr_should_notify_status(&base, &changed, 1, 2000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	changed = base; changed.external = 0;
	assert(sheng_battmgr_should_notify_status(&base, &changed, 1, 2000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	changed = base; changed.adapter_nom_mv = 9000;
	assert(sheng_battmgr_should_notify_status(&base, &changed, 1, 2000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	changed = base; changed.adapter_watts = 67;
	assert(sheng_battmgr_should_notify_status(&base, &changed, 1, 2000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	changed = base; changed.adapter_family = 0xe000400au;
	assert(sheng_battmgr_should_notify_status(&base, &changed, 1, 2000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	changed = base; changed.ac_pending_drop = 1;
	assert(sheng_battmgr_should_notify_status(&base, &changed, 1, 2000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 1);
	assert(sheng_battmgr_should_notify_status(&base, NULL, 1, 35000u, 1000u, SHENG_BATTMGR_STATUS_HEARTBEAT_MS) == 0);

	printf("PASS: battery_snapshot_host (single-cell BP4G + Mac SDP + 50W Qi + prop 11 + WLS 0x47 + nominal mV + status notify)\n");
	return 0;
}
