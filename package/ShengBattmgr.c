/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengBattmgr.h"

static const struct {uint8_t opcode, property, slow;} kFields[BmFields] = {
    [BmStatus] = {SHENG_BATTMGR_OP_BATTERY_GET, 0, 0},
    [BmPresent] = {SHENG_BATTMGR_OP_BATTERY_GET, 2, 0},
    [BmCapacity] = {SHENG_BATTMGR_OP_BATTERY_GET, 4, 0},
    [BmVoltage] = {SHENG_BATTMGR_OP_BATTERY_GET, 7, 0},
    [BmCurrent] = {SHENG_BATTMGR_OP_BATTERY_GET, 9, 0},
    [BmTemperature] = {SHENG_BATTMGR_OP_BATTERY_GET, 13, 0},
    [BmCharge] = {SHENG_BATTMGR_OP_BATTERY_GET, 15, 0},
    [BmUsbOnline] = {SHENG_BATTMGR_OP_USB_GET, 0, 0},
    [BmUsbType] = {SHENG_BATTMGR_OP_USB_GET, 6, 0},
    [BmUsbVoltage] = {SHENG_BATTMGR_OP_USB_GET, 1, 0},
    [BmUsbCurrent] = {SHENG_BATTMGR_OP_USB_GET, 3, 0},
    [BmWlsOnline] = {SHENG_BATTMGR_OP_WLS_GET, 0, 0},
    [BmWlsVoltage] = {SHENG_BATTMGR_OP_WLS_GET, 1, 0},
    [BmWlsCurrent] = {SHENG_BATTMGR_OP_WLS_GET, 3, 0},
    [BmWlsMax] = {SHENG_BATTMGR_OP_WLS_GET, 4, 0},
    [BmTimeToEmpty] = {SHENG_BATTMGR_OP_BATTERY_GET, 21, 0},
    [BmTimeToFull] = {SHENG_BATTMGR_OP_BATTERY_GET, 20, 0},
    [BmGauge1Remaining] = {SHENG_BATTMGR_OP_BOARD_GET, 0x8a, 0},
    [BmGauge1Full] = {SHENG_BATTMGR_OP_BOARD_GET, 0x8b, 0},
    [BmFull] = {SHENG_BATTMGR_OP_BATTERY_GET, 18, 1},
    [BmDesign] = {SHENG_BATTMGR_OP_BATTERY_GET, 17, 1},
    [BmCycles] = {SHENG_BATTMGR_OP_BATTERY_GET, 16, 1},
    [BmUsbAdapter] = {SHENG_BATTMGR_OP_USB_GET, 7, 0},
    [BmUsbLimit] = {SHENG_BATTMGR_OP_USB_GET, 5, 0},
    [BmUsbMax] = {SHENG_BATTMGR_OP_USB_GET, 4, 0},
    [BmChargeType] = {SHENG_BATTMGR_OP_BATTERY_GET, 3, 0},
    [BmThermalLevel] = {SHENG_BATTMGR_OP_BATTERY_GET, 10, 0},
    [BmChargeCurrent] = {SHENG_BATTMGR_OP_BATTERY_GET, 12, 0},
    [BmRealType] = {SHENG_BATTMGR_OP_BOARD_GET, 0x07, 0},
    [BmPowerMax] = {SHENG_BATTMGR_OP_BOARD_GET, 0x33, 0},
    [BmPdVerified] = {SHENG_BATTMGR_OP_BOARD_GET, 0x18, 0},
    [BmAuthentic] = {SHENG_BATTMGR_OP_BOARD_GET, 0x03, 1},
    [BmInputSuspend] = {SHENG_BATTMGR_OP_BOARD_GET, SHENG_BATTMGR_INPUT_SUSPEND, 0},
    [BmSmartChg] = {SHENG_BATTMGR_OP_BOARD_GET, SHENG_BATTMGR_SMART_CHG, 0},
    [BmHealth] = {SHENG_BATTMGR_OP_BATTERY_GET, 1, 1},
    [BmSoh] = {SHENG_BATTMGR_OP_BATTERY_GET, 5, 1},
    [BmThermalLevelMax] = {SHENG_BATTMGR_OP_BATTERY_GET, SHENG_BATTMGR_PROP_THERMAL_FCC_LIMIT, 1},
};
#define NO_CYCLE 0xff

static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void header(uint8_t *out, uint32_t opcode)
{
    put32(out, SHENG_BATTMGR_OWNER);
    put32(out + 4, SHENG_BATTMGR_TYPE_REQUEST);
    put32(out + 8, opcode);
}

static uint32_t smart_chg_payload(const ShengBattmgr *b, int8_t action)
{
    if (action == 1) {
        const uint32_t flag = b->smart_chg_mode == 2 ? SHENG_SMART_CHG_GLOBAL_ENABLE : SHENG_SMART_CHG_NAV_ENABLE;
        return ((uint32_t)b->charge_limit_pct << 16) | flag;
    }
    if (b->smart_chg_clear_stage >= 2) return 0u;
    return b->smart_chg_mode == 2 ? SHENG_SMART_CHG_GLOBAL_DISABLE : SHENG_SMART_CHG_NAV_DISABLE;
}

static void check_charge_limit(ShengBattmgr *b);

void sheng_battmgr_init(ShengBattmgr *b)
{
    for (unsigned i = 0; i < sizeof *b; ++i) ((uint8_t *)b)[i] = 0;
    b->cursor = NO_CYCLE;
    b->last_timeout = -1;
    b->sdp_limit_ua = 500000u; /* USB 2.0 SDP standard default (500 mA) */
    b->limit_port = -1;
    b->suspend_wanted = b->suspend_acked = b->suspend_in_flight = -1;
    b->thermal_wanted = b->thermal_acked = b->thermal_in_flight = -1;
    b->wls_thermal_wanted = b->wls_thermal_acked = b->wls_thermal_in_flight = -1;
    b->input_wanted = b->input_acked = b->input_in_flight = -1;
}

void sheng_battmgr_set_charge_limit(ShengBattmgr *b, uint32_t limit_pct)
{
    if (limit_pct != 0u && (limit_pct < SHENG_BATTMGR_CHARGE_LIMIT_MIN || limit_pct > SHENG_BATTMGR_CHARGE_LIMIT_MAX))
        limit_pct = 0u;
    if (b->charge_limit_pct == (uint8_t)limit_pct) return;
    const uint8_t was_faulted = b->charge_limit_faulted;
    b->charge_limit_pct = (uint8_t)limit_pct;
    b->charge_limit_faulted = 0;
    if (limit_pct == 0u) {
        if (b->suspend_wanted == 0) {
            if (b->smart_chg_clear_stage == 0) b->smart_chg_clear_stage = 1;
        } else if (b->charge_suspended_by_us || b->smart_chg_applied_pct ||
                   b->suspend_wanted == 1 || b->suspend_in_flight >= 0 || b->suspend_acked == 1) {
            b->suspend_wanted = 0;
            b->suspend_acked = -1;
            b->suspend_tries = 0;
            b->suspend_verify_pending = 0;
            b->smart_chg_clear_stage = 1;
        } else {
            b->suspend_wanted = -1;
            b->suspend_acked = -1;
            b->suspend_tries = 0;
            b->suspend_verify_pending = 0;
            b->smart_chg_clear_stage = 0;
            b->smart_chg_mode = 0;
        }
    } else {
        if (was_faulted || b->smart_chg_mode == 0) b->smart_chg_mode = 1;
        b->smart_chg_clear_stage = 0;
        if (b->cycles_done > 0) {
            b->suspend_wanted = 1;
            b->suspend_acked = -1;
            b->suspend_tries = 0;
            b->suspend_verify_pending = 0;
        }
    }
}

uint32_t sheng_battmgr_thermal_level_max(const ShengBattmgr *b)
{
    /* Official Xiaomi 13 qti_battery_charger.ko: num_thermal_levels = 16 (indices 0..15).
     * BATT_PROP 11 reports thermal_fcc_ua (uA ceiling), NOT the thermal level count. */
    (void)b;
    return SHENG_BATTMGR_THERMAL_MAX_DEFAULT;
}

void sheng_battmgr_set_thermal_level(ShengBattmgr *b, int level)
{
    if (!b) return;
    if (level < 0) {
        b->thermal_wanted = -1;
        b->thermal_tries = 0;
        return;
    }
    const uint32_t max_lvl = sheng_battmgr_thermal_level_max(b);
    if ((uint32_t)level > max_lvl) level = (int)max_lvl;
    if (b->thermal_wanted == (int8_t)level) return;
    b->thermal_wanted = (int8_t)level;
    b->thermal_tries = 0;
}

void sheng_battmgr_set_wls_thermal_level(ShengBattmgr *b, int level)
{
    if (!b) return;
    if (level < 0) {
        b->wls_thermal_wanted = -1;
        b->wls_thermal_tries = 0;
        return;
    }
    const uint32_t max_lvl = sheng_battmgr_thermal_level_max(b);
    if ((uint32_t)level > max_lvl) level = (int)max_lvl;
    if (b->wls_thermal_wanted == (int8_t)level) return;
    b->wls_thermal_wanted = (int8_t)level;
    b->wls_thermal_tries = 0;
}

void sheng_battmgr_set_fcc_ua(ShengBattmgr *b, uint32_t fcc_ua)
{
    if (!b) return;
    if (fcc_ua == 0u) {
        b->fcc_wanted = 0u;
        b->fcc_tries = 0;
        return;
    }
    uint32_t ceil_ua = SHENG_BATTMGR_FCC_DEFAULT_UA;
    if (((b->valid >> BmThermalLevelMax) & 1u) != 0 &&
        b->value[BmThermalLevelMax] >= 1000000 &&
        (uint32_t)b->value[BmThermalLevelMax] < ceil_ua) {
        ceil_ua = (uint32_t)b->value[BmThermalLevelMax];
    }
    if (fcc_ua < SHENG_BATTMGR_FCC_MIN_UA) fcc_ua = SHENG_BATTMGR_FCC_MIN_UA;
    if (fcc_ua > ceil_ua) fcc_ua = ceil_ua;
    if (b->fcc_wanted == fcc_ua) return;
    b->fcc_wanted = fcc_ua;
    b->fcc_tries = 0;
}

void sheng_battmgr_set_input_suspend(ShengBattmgr *b, int on)
{
    if (!b || b->input_wanted == (on != 0)) return;
    b->input_wanted = on != 0;
    b->input_tries = 0;
}

int sheng_battmgr_busy(const ShengBattmgr *b)
{
    if (!b) return 0;
    return b->in_flight || b->limit_in_flight ||
           b->suspend_in_flight >= 0 || b->thermal_in_flight >= 0 ||
           b->wls_thermal_in_flight >= 0 || b->fcc_in_flight != 0u || b->input_in_flight >= 0;
}

uint32_t sheng_battmgr_enable_request(uint8_t out[SHENG_BATTMGR_ENABLE_BYTES])
{
    header(out, SHENG_BATTMGR_OP_REQUEST_NOTIFICATION);
    put32(out + 12, 0);
    put32(out + 16, 0);
    put32(out + 20, 1);
    put32(out + 24, 100);
    return SHENG_BATTMGR_ENABLE_BYTES;
}

static void skip_to_wanted(ShengBattmgr *b)
{
    while (b->cursor < BmFields && kFields[b->cursor].slow && !b->slow_due) b->cursor++;
}

static void advance(ShengBattmgr *b)
{
    b->in_flight = 0;
    b->cursor++;
    skip_to_wanted(b);
}

void sheng_battmgr_refresh(ShengBattmgr *b, int slow)
{
    if (b->cursor != NO_CYCLE) {b->refresh_wanted = 1 + (slow != 0); return;}
    b->thermal_tries = 0;
    b->wls_thermal_tries = 0;
    b->fcc_tries = 0;
    b->slow_due = slow || !(b->valid & (UINT64_C(1) << BmFull));
    b->cursor = 0;
    b->in_flight = 0;
    skip_to_wanted(b);
}

uint32_t sheng_battmgr_next(ShengBattmgr *b, uint8_t out[SHENG_BATTMGR_REQUEST_BYTES])
{
    if (sheng_battmgr_busy(b)) return 0;
    if (b->suspend_wanted >= 0 && b->suspend_wanted != b->suspend_acked && b->suspend_tries < SHENG_BATTMGR_SUSPEND_MAX_TRIES) {
        if (b->suspend_wanted == 1 && b->smart_chg_mode == 0) b->smart_chg_mode = 1;
        if (b->suspend_wanted == 0 && b->smart_chg_clear_stage == 0) b->smart_chg_clear_stage = 1;
        const uint32_t val = smart_chg_payload(b, b->suspend_wanted);
        header(out, SHENG_BATTMGR_OP_BOARD_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_SMART_CHG);
        put32(out + 20, val);
        b->suspend_in_flight = b->suspend_wanted;
        b->suspend_in_flight_val = val;
        b->suspend_acked = -1;
        b->suspend_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->thermal_wanted >= 0 && b->thermal_wanted != b->thermal_acked && b->thermal_tries < 3) {
        header(out, SHENG_BATTMGR_OP_BATTERY_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_PROP_THERMAL_LEVEL);
        put32(out + 20, (uint32_t)b->thermal_wanted);
        b->thermal_in_flight = b->thermal_wanted;
        b->thermal_acked = -1;
        b->thermal_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->wls_thermal_wanted >= 0 && b->wls_thermal_wanted != b->wls_thermal_acked && b->wls_thermal_tries < 3) {
        header(out, SHENG_BATTMGR_OP_BOARD_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_WLS_THERMAL_LEVEL);
        put32(out + 20, (uint32_t)b->wls_thermal_wanted);
        b->wls_thermal_in_flight = b->wls_thermal_wanted;
        b->wls_thermal_acked = -1;
        b->wls_thermal_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->fcc_wanted != 0u && b->fcc_wanted != b->fcc_acked && b->fcc_tries < 3) {
        header(out, SHENG_BATTMGR_OP_BATTERY_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_PROP_CHARGE_CURRENT);
        put32(out + 20, b->fcc_wanted);
        b->fcc_in_flight = b->fcc_wanted;
        b->fcc_acked = 0u;
        b->fcc_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->input_wanted >= 0 && b->input_wanted != b->input_acked && b->input_tries < 3) {
        header(out, SHENG_BATTMGR_OP_BOARD_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_INPUT_SUSPEND);
        put32(out + 20, (uint32_t)b->input_wanted);
        b->input_in_flight = b->input_wanted;
        b->input_acked = -1;
        b->input_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->limit_due) {
        header(out, SHENG_BATTMGR_OP_USB_SET);
        put32(out + 12, 0);
        put32(out + 16, 5);
        put32(out + 20, b->limit_due);
        b->limit_in_flight = b->limit_due;
        b->limit_due = 0;
        b->limit_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->cursor == NO_CYCLE || b->cursor >= BmFields) return 0;
    header(out, kFields[b->cursor].opcode);
    put32(out + 12, 0);
    put32(out + 16, kFields[b->cursor].property);
    put32(out + 20, 0);
    b->in_flight = 1;
    return SHENG_BATTMGR_REQUEST_BYTES;
}

static uint32_t wanted_limit(const ShengBattmgr *b, int port)
{
    return port == 1 ? b->sdp_limit_ua : port == 3 ? 1500000u : 0u;
}

static void check_limit(ShengBattmgr *b)
{
    const int adap = (b->valid >> BmUsbAdapter) & 1u ? b->value[BmUsbAdapter] : 0;
    if (adap == 6 || adap == 7 || adap == 8) return;
    const int real_type = (b->valid >> BmRealType) & 1u ? b->value[BmRealType] : 0;
    const int port = real_type > 0 ? real_type : (adap > 0 ? adap : ((b->valid >> BmUsbType) & 1u ? b->value[BmUsbType] : 0));
    if (port != b->limit_port) {b->limit_port = port; b->limit_tries = 0;}
    const uint32_t want = wanted_limit(b, port);
    if (!want || b->limit_tries >= 3) return;
    if ((b->valid >> BmUsbLimit) & 1u && b->value[BmUsbLimit] >= (int32_t)want - 100000) return;
    b->limit_due = want;
}

static void smart_chg_fallback_clear(ShengBattmgr *b)
{
    b->charge_limit_faulted = 1;
    b->suspend_verify_pending = 0;
    b->suspend_wanted = 0;
    b->suspend_acked = -1;
    b->suspend_tries = 0;
    b->smart_chg_clear_stage = 1;
}

static void smart_chg_give_up_clear(ShengBattmgr *b)
{
    b->charge_limit_faulted = 1;
    b->suspend_verify_pending = 0;
    b->suspend_wanted = -1;
    b->suspend_acked = -1;
    b->suspend_tries = 0;
    b->charge_suspended_by_us = 0;
    b->smart_chg_applied_pct = 0;
    b->smart_chg_clear_stage = 0;
    b->smart_chg_mode = 0;
}

static void check_charge_limit(ShengBattmgr *b)
{
    if (b->suspend_verify_pending > 1) {
        b->suspend_verify_pending = 1;
        return;
    }
    if (b->suspend_verify_pending == 1) {
        b->suspend_verify_pending = 0;
        const int read_ok = ((b->valid >> BmSmartChg) & 1u) != 0;
        const uint32_t rb = read_ok ? (uint32_t)b->value[BmSmartChg] : 0u;
        if (b->suspend_acked == 1) {
            if (read_ok && rb != 0u) {
                b->charge_suspended_by_us = 1;
                b->smart_chg_applied_pct = b->charge_limit_pct;
                b->smart_chg_clear_stage = 0;
                b->suspend_tries = 0;
                if (b->suspend_wanted == 1) b->suspend_wanted = -1;
            } else if (read_ok && rb == 0u && b->smart_chg_mode == 1) {
                b->smart_chg_mode = 2;
                b->charge_suspended_by_us = 0;
                b->smart_chg_applied_pct = 0;
                b->suspend_acked = -1;
                b->suspend_tries = 0;
                b->suspend_wanted = 1;
                return;
            } else {
                b->suspend_result = -5;
                b->errors++;
                b->suspend_acked = -1;
                if (b->suspend_tries >= SHENG_BATTMGR_SUSPEND_MAX_TRIES) {
                    smart_chg_fallback_clear(b);
                    return;
                }
                b->suspend_wanted = 1;
                return;
            }
        } else if (b->suspend_acked == 0) {
            if (read_ok && rb == 0u) {
                b->charge_suspended_by_us = 0;
                b->smart_chg_applied_pct = 0;
                b->smart_chg_mode = 0;
                b->smart_chg_clear_stage = 0;
                b->suspend_tries = 0;
                if (b->suspend_wanted == 0) b->suspend_wanted = -1;
            } else if (read_ok && rb != 0u && b->smart_chg_clear_stage < 2) {
                b->smart_chg_clear_stage = 2;
                b->suspend_acked = -1;
                b->suspend_tries = 0;
                b->suspend_wanted = 0;
                return;
            } else {
                b->suspend_result = -5;
                b->errors++;
                b->suspend_acked = -1;
                if (b->suspend_tries >= SHENG_BATTMGR_SUSPEND_MAX_TRIES) {
                    smart_chg_give_up_clear(b);
                    return;
                }
                b->suspend_wanted = 0;
                return;
            }
        }
    }

    if (b->charge_limit_pct == 0 || b->charge_limit_faulted) {
        if (b->charge_suspended_by_us || b->smart_chg_applied_pct || b->suspend_wanted == 1) {
            if (b->suspend_wanted != 0) {
                b->suspend_wanted = 0;
                b->suspend_acked = -1;
                b->suspend_tries = 0;
                b->suspend_verify_pending = 0;
                if (b->smart_chg_clear_stage == 0) b->smart_chg_clear_stage = 1;
            }
        }
        return;
    }

    if (b->suspend_in_flight >= 0 || b->suspend_wanted >= 0 || b->suspend_verify_pending > 0) return;

    if (b->smart_chg_applied_pct != b->charge_limit_pct) {
        if (b->smart_chg_mode == 0) b->smart_chg_mode = 1;
        b->smart_chg_clear_stage = 0;
        b->suspend_wanted = 1;
        b->suspend_acked = -1;
        b->suspend_tries = 0;
        return;
    }

    ShengBatterySnapshot s;
    sheng_battmgr_snapshot(b, &s);
    if (s.external && b->charge_suspended_by_us && ((b->valid >> BmSmartChg) & 1u) != 0 && b->value[BmSmartChg] == 0) {
        if (b->smart_chg_mode == 0) b->smart_chg_mode = 1;
        b->charge_suspended_by_us = 0;
        b->smart_chg_clear_stage = 0;
        b->suspend_wanted = 1;
        b->suspend_acked = -1;
        b->suspend_tries = 0;
    }
}

static int finish(ShengBattmgr *b)
{
    if (b->cursor == NO_CYCLE || b->cursor < BmFields) return 0;
    b->cursor = NO_CYCLE;
    b->cycles_done++;
    check_limit(b);
    check_charge_limit(b);
    if (b->refresh_wanted) {
        const int slow = b->refresh_wanted == 2;
        b->refresh_wanted = 0;
        sheng_battmgr_refresh(b, slow);
    }
    return 1;
}

void sheng_battmgr_timeout(ShengBattmgr *b)
{
    if (b->suspend_in_flight >= 0) {
        const int8_t sent = b->suspend_in_flight;
        const uint32_t sent_val = b->suspend_in_flight_val;
        b->suspend_in_flight = -1;
        b->suspend_in_flight_val = 0;
        b->suspend_acked = -1;
        b->suspend_result = -60;
        b->timeouts++;
        if (b->suspend_wanted == sent && sent_val == smart_chg_payload(b, sent) &&
            b->suspend_tries >= SHENG_BATTMGR_SUSPEND_MAX_TRIES) {
            if (sent == 1) smart_chg_fallback_clear(b);
            else smart_chg_give_up_clear(b);
        }
        return;
    }
    if (b->thermal_in_flight >= 0) {b->thermal_in_flight = -1; b->thermal_result = -60; b->timeouts++; return;}
    if (b->wls_thermal_in_flight >= 0) {b->wls_thermal_in_flight = -1; b->wls_thermal_result = -60; b->timeouts++; return;}
    if (b->input_in_flight >= 0) {b->input_in_flight = -1; b->input_result = -60; b->timeouts++; return;}
    if (b->fcc_in_flight != 0u) {b->fcc_in_flight = 0u; b->fcc_result = -60; b->timeouts++; return;}
    if (b->limit_in_flight) {b->limit_in_flight = 0; b->limit_result = -60; b->timeouts++; return;}
    if (b->cursor == NO_CYCLE || !b->in_flight) return;
    b->timeouts++;
    b->last_timeout = b->cursor;
    b->valid &= ~(UINT64_C(1) << b->cursor);
    advance(b);
    finish(b);
}

int sheng_battmgr_receive(ShengBattmgr *b, const uint8_t *data, uint32_t length)
{
    if (length < 12 || le32(data) != SHENG_BATTMGR_OWNER) {b->ignored++; return BmIgnored;}
    const uint32_t type = le32(data + 4), opcode = le32(data + 8);
    if (opcode == SHENG_BATTMGR_OP_NOTIFICATION) {
        b->notifications++;
        sheng_battmgr_refresh(b, 0);
        return BmNotified;
    }
    if (type != SHENG_BATTMGR_TYPE_REQUEST) {b->ignored++; return BmIgnored;}
    if (opcode == SHENG_BATTMGR_OP_REQUEST_NOTIFICATION) {b->enabled = 1; return BmEnabled;}
    if (opcode == SHENG_BATTMGR_OP_BOARD_SET) {
        if (length < 24) {b->ignored++; return BmIgnored;}
        const uint32_t prop = le32(data + 12);
        if (prop == SHENG_BATTMGR_WLS_THERMAL_LEVEL) {
            if (b->wls_thermal_in_flight < 0) {b->ignored++; return BmIgnored;}
            b->wls_thermal_result = (int32_t)le32(data + 20);
            if (!b->wls_thermal_result) {
                b->wls_thermal_acked = b->wls_thermal_in_flight;
                b->wls_thermal_sets++;
            } else {
                b->errors++;
            }
            b->wls_thermal_in_flight = -1;
            return BmAnswer;
        }
        if (prop == SHENG_BATTMGR_INPUT_SUSPEND) {
            if (b->input_in_flight < 0) {b->ignored++; return BmIgnored;}
            b->input_result = (int32_t)le32(data + 20);
            if (!b->input_result) b->input_acked = b->input_in_flight;
            else b->errors++;
            b->input_in_flight = -1;
            return BmAnswer;
        }
        if (prop == SHENG_BATTMGR_SMART_CHG) {
            if (b->suspend_in_flight < 0) {b->ignored++; return BmIgnored;}
            const int8_t sent = b->suspend_in_flight;
            const uint32_t sent_val = b->suspend_in_flight_val;
            b->suspend_in_flight = -1;
            b->suspend_in_flight_val = 0;
            b->suspend_result = (int32_t)le32(data + 20);
            const int matches_current = b->suspend_wanted == sent && sent_val == smart_chg_payload(b, sent);
            if (!b->suspend_result) {
                b->suspend_sets++;
                if (matches_current) {
                    b->suspend_acked = sent;
                    const int passed_field = b->cursor != NO_CYCLE && b->cursor > BmSmartChg;
                    b->suspend_verify_pending = passed_field ? 2 : 1;
                    if (b->cursor == NO_CYCLE || passed_field)
                        sheng_battmgr_refresh(b, 0);
                } else {
                    b->suspend_acked = -1;
                    if (sent == 1) b->smart_chg_applied_pct = (uint8_t)(sent_val >> 16);
                }
            } else {
                b->errors++;
                b->suspend_acked = -1;
                if (matches_current && b->suspend_tries >= SHENG_BATTMGR_SUSPEND_MAX_TRIES) {
                    if (sent == 1) {
                        if (b->charge_suspended_by_us || b->smart_chg_applied_pct) {
                            smart_chg_fallback_clear(b);
                        } else {
                            b->charge_limit_faulted = 1;
                            b->suspend_wanted = -1;
                            b->suspend_verify_pending = 0;
                            b->smart_chg_mode = 0;
                            b->smart_chg_clear_stage = 0;
                        }
                    } else {
                        smart_chg_give_up_clear(b);
                    }
                }
            }
            return BmAnswer;
        }
        b->ignored++;
        return BmIgnored;
    }
    if (opcode == SHENG_BATTMGR_OP_BATTERY_SET) {
        if (length < 24) {b->ignored++; return BmIgnored;}
        const uint32_t prop = le32(data + 12);
        if (prop == SHENG_BATTMGR_PROP_THERMAL_LEVEL) {
            if (b->thermal_in_flight < 0) {b->ignored++; return BmIgnored;}
            b->thermal_result = (int32_t)le32(data + 20);
            if (!b->thermal_result) {
                b->thermal_acked = b->thermal_in_flight;
                b->thermal_sets++;
            } else {
                b->errors++;
            }
            b->thermal_in_flight = -1;
            return BmAnswer;
        }
        if (prop == SHENG_BATTMGR_PROP_CHARGE_CURRENT) {
            if (b->fcc_in_flight == 0u) {b->ignored++; return BmIgnored;}
            b->fcc_result = (int32_t)le32(data + 20);
            if (!b->fcc_result) {
                b->fcc_acked = b->fcc_in_flight;
                b->fcc_sets++;
            } else {
                b->errors++;
            }
            b->fcc_in_flight = 0u;
            return BmAnswer;
        }
        b->ignored++;
        return BmIgnored;
    }
    if (opcode == SHENG_BATTMGR_OP_USB_SET) {
        if (!b->limit_in_flight || length < 24 || le32(data + 12) != 5) {b->ignored++; return BmIgnored;}
        b->limit_result = (int32_t)le32(data + 20);
        if (!b->limit_result) b->limit_sets++;
        b->limit_in_flight = 0;
        sheng_battmgr_refresh(b, 0);
        return BmAnswer;
    }
    if (b->cursor == NO_CYCLE || b->cursor >= BmFields || !b->in_flight || length < 24) {b->ignored++; return BmIgnored;}
    const uint32_t property = le32(data + 12), value = le32(data + 16), result = le32(data + 20);
    if (opcode != kFields[b->cursor].opcode || property != kFields[b->cursor].property) {b->ignored++; return BmIgnored;}
    b->responses++;
    if (result) {
        b->errors++;
        b->valid &= ~(UINT64_C(1) << b->cursor);
    } else {
        b->value[b->cursor] = (int32_t)value;
        b->valid |= UINT64_C(1) << b->cursor;
        b->charge_known |= (UINT64_C(1) << b->cursor) &
            ((UINT64_C(1) << BmStatus) | (UINT64_C(1) << BmUsbOnline) | (UINT64_C(1) << BmWlsOnline));
    }
    advance(b);
    return finish(b) ? BmCycleDone : BmAnswer;
}

static uint32_t family(int type)
{
    switch (type) {
    case 1: return 0xe0004000u;
    case 2: return 0xe0004004u;
    case 3: return 0xe0004005u;
    case 5: return 0xe0004009u;
    case 6: case 7: case 8: return 0xe000400au;
    default: return 0xe0004007u;
    }
}

int sheng_battmgr_max_capacity_percent(int full_mah, int design_mah)
{
    if (full_mah <= 0 || design_mah <= 0) return 0;
    const int pct = (int)(((int64_t)full_mah * 100 + design_mah / 2) / design_mah);
    return pct < 1 ? 1 : pct > 100 ? 100 : pct;
}

const char *sheng_battmgr_adapter_description(uint32_t adapter_family)
{
    switch (adapter_family) {
    case 0xe000400bu: return "wireless charger";
    case 0xe000400au: return "pd charger";
    case 0xe0004004u:
    case 0xe0004009u: return "usb charger";
    case 0xe0004000u:
    case 0xe0004005u: return "usb host";
    default:          return "unknown";
    }
}

void sheng_battmgr_snapshot(const ShengBattmgr *b, ShengBatterySnapshot *s)
{
#define HAS(f) ((int)(((b->valid | b->charge_known) >> (f)) & 1u))
#define V(f) (b->value[(f)])
    const int status = HAS(BmStatus) ? V(BmStatus) : 0;
    s->present = HAS(BmPresent) ? V(BmPresent) != 0 : HAS(BmCapacity);
    const int usb_online = HAS(BmUsbOnline) && V(BmUsbOnline) != 0;
    const int wls_online = HAS(BmWlsOnline) && V(BmWlsOnline) != 0;
    s->external_known = HAS(BmUsbOnline) || HAS(BmWlsOnline);
    s->status_known = HAS(BmStatus);
    s->usb_online = usb_online;
    s->wireless = wls_online && !usb_online;
    s->external = usb_online || wls_online;

    /* Single-cell 1S BP4G (4500 mAh): prefer ADSP BATT_CAPACITY (0.01%), falling back to FG1 (0x8a/0x8b). */
    const int fg1 = HAS(BmGauge1Remaining) && HAS(BmGauge1Full) && V(BmGauge1Full) > 0;
    const int64_t fg1_rem = fg1 && V(BmGauge1Remaining) > 0 ? (int64_t)V(BmGauge1Remaining) : 0;
    const int64_t fg1_full = fg1 ? (int64_t)V(BmGauge1Full) : 0;
    int percent = HAS(BmCapacity) ? (V(BmCapacity) + 50) / 100
                                  : fg1_full > 0 ? (int)((fg1_rem * 100 + fg1_full / 2) / fg1_full) : 0;
    s->percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    s->charge_known = HAS(BmCapacity) || fg1_full > 0;
    s->voltage_mv = HAS(BmVoltage) ? V(BmVoltage) / 1000 : 0;
    s->current_ma = HAS(BmCurrent) ? -V(BmCurrent) / 1000 : 0;
    int adapter = 0;
    if (usb_online) {
        adapter = HAS(BmUsbAdapter) && V(BmUsbAdapter) > 0 ? V(BmUsbAdapter) : HAS(BmUsbType) ? V(BmUsbType) : 0;
        if (adapter < 6 && HAS(BmRealType) && V(BmRealType) >= 6 && V(BmRealType) <= 8) adapter = V(BmRealType);
    }
    const int bypass_holding = s->external && b->charge_suspended_by_us && b->charge_limit_pct > 0 &&
                               s->percent >= (int)b->charge_limit_pct && (!HAS(BmCurrent) || s->current_ma <= 150);
    s->charge_inhibited = bypass_holding;
    s->charging = s->external && status == 1 && !bypass_holding;
    s->fully_charged = s->external && (status == 4 || s->percent == 100);
    s->warn = s->present && s->external_known && !s->external && s->charge_known && s->percent <= 10;
    /* Honor MiCode fuxi shutdown-voltage = 3150 mV as a hardware critical-level backstop when discharging. */
    const int low_volt_crit = s->voltage_mv > 0 && s->voltage_mv <= SHENG_BATTMGR_SHUTDOWN_MV;
    s->critical = s->present && s->external_known && !s->external && (s->percent <= 2 || low_volt_crit);
    s->temperature_valid = HAS(BmTemperature) && V(BmTemperature) >= -4000 && V(BmTemperature) <= 9000;
    s->temperature = s->temperature_valid ? V(BmTemperature) : 0;
    /* Official qti_battery_charger.ko: BATT_CHG_COUNTER (prop 15) returns mAh (e.g. 3354), not uAh.
     * Prefer single-cell FG1 remaining (0x8a) and guard both against mAh vs uAh scale. */
    if (HAS(BmGauge1Remaining) && V(BmGauge1Remaining) > 0) {
        const int64_t r = (int64_t)V(BmGauge1Remaining);
        s->raw_mah = (int)(r > 100000 ? r / 1000 : r);
    } else if (HAS(BmCharge) && V(BmCharge) > 0) {
        const int64_t c = (int64_t)V(BmCharge);
        s->raw_mah = (int)(c > 100000 ? c / 1000 : c);
    } else {
        s->raw_mah = 0;
    }
    s->full_mah = HAS(BmFull) ? V(BmFull) / 1000 : 0;
    s->design_mah = HAS(BmDesign) ? V(BmDesign) / 1000 : 0;
    s->cycles = HAS(BmCycles) ? V(BmCycles) : 0;
    s->time_to_empty_min = HAS(BmTimeToEmpty) && V(BmTimeToEmpty) > 0 && V(BmTimeToEmpty) < 100 * 3600 ? V(BmTimeToEmpty) / 60 : -1;
    s->time_to_full_min = HAS(BmTimeToFull) && V(BmTimeToFull) > 0 && V(BmTimeToFull) < 100 * 3600 ? V(BmTimeToFull) / 60 : -1;
    if (usb_online) {
        s->adapter_family = family(adapter);
        s->adapter_mv = HAS(BmUsbVoltage) && V(BmUsbVoltage) > 0 ? V(BmUsbVoltage) / 1000 : 0;
        const int32_t raw_ma = HAS(BmUsbMax) && V(BmUsbMax) > 0 ? V(BmUsbMax)
                             : (HAS(BmUsbCurrent) && V(BmUsbCurrent) > 0 ? V(BmUsbCurrent) : 0);
        s->adapter_ma = raw_ma / 1000;
        const int measured_watts = (int)(((int64_t)s->adapter_mv * s->adapter_ma + 500000) / 1000000);
        const int verified_pd = adapter >= 6 && adapter <= 8 && HAS(BmPdVerified) && V(BmPdVerified) != 0;
        s->adapter_watts = HAS(BmPowerMax) && V(BmPowerMax) > 0 && (verified_pd || measured_watts <= 0)
            ? V(BmPowerMax) : measured_watts;
    } else if (wls_online) {
        /* 50W Qi wireless (IDT P9418): clamp negative ADSP offline sentinel (-1000) to 0. */
        s->adapter_family = 0xe000400bu;
        s->adapter_mv = HAS(BmWlsVoltage) && V(BmWlsVoltage) > 0 ? V(BmWlsVoltage) / 1000 : 0;
        const int32_t raw_wls_ua = HAS(BmWlsMax) && V(BmWlsMax) > 0 ? V(BmWlsMax)
                                 : (HAS(BmWlsCurrent) && V(BmWlsCurrent) > 0 ? V(BmWlsCurrent) : 0);
        s->adapter_ma = raw_wls_ua / 1000;
        const int measured_watts = (int)(((int64_t)s->adapter_mv * s->adapter_ma + 500000) / 1000000);
        s->adapter_watts = measured_watts > 0 ? measured_watts
                         : (HAS(BmPowerMax) && V(BmPowerMax) > 0 ? V(BmPowerMax) : 0);
    } else {
        s->adapter_family = 0;
        s->adapter_mv = s->adapter_ma = s->adapter_watts = 0;
    }
    s->health_valid = HAS(BmHealth);
    s->health = s->health_valid ? V(BmHealth) : 0;
    if (HAS(BmSoh) && V(BmSoh) >= 1 && V(BmSoh) <= 120) {
        s->soh = V(BmSoh) > 100 ? 100 : V(BmSoh);
    } else {
        s->soh = 0;
    }
    if (s->soh > 0) {
        s->max_capacity_percent = s->soh;
    } else {
        s->max_capacity_percent = sheng_battmgr_max_capacity_percent(s->full_mah, s->design_mah);
    }
    const int bad_hw_health = s->health_valid &&
        s->health != 0 && s->health != 1 && s->health != 11 && s->health != 12;
    const int degraded_soh = s->max_capacity_percent > 0 && s->max_capacity_percent < 80;
    s->health_good = !(bad_hw_health || degraded_soh);
#undef HAS
#undef V
}

void sheng_battmgr_ac_debounce_init(ShengAcDebounce *d)
{
    d->effective = -1;
    d->confirms = 0;
    d->drop_pending = 0;
    d->drop_start_ms = 0;
    d->last_confirm_ms = 0;
}

int sheng_battmgr_ac_debounce(ShengAcDebounce *d, int external_known, int raw_external,
                              int ucsi_disconnected, uint64_t now_ms, int *effective_out)
{
    if (!external_known) {
        if (effective_out) *effective_out = d->effective > 0 ? 1 : 0;
        return d->drop_pending ? BmAcDebouncePending : BmAcDebounceStable;
    }
    const int raw = raw_external != 0;
    if (d->effective < 0 || raw) {
        d->effective = (int8_t)raw;
        d->confirms = 0;
        d->drop_pending = 0;
        d->drop_start_ms = 0;
        d->last_confirm_ms = 0;
        if (effective_out) *effective_out = raw;
        return BmAcDebounceStable;
    }
    if (d->effective == 0 || ucsi_disconnected) {
        d->effective = 0;
        d->confirms = 0;
        d->drop_pending = 0;
        d->drop_start_ms = 0;
        d->last_confirm_ms = 0;
        if (effective_out) *effective_out = 0;
        return BmAcDebounceStable;
    }
    if (!d->drop_pending) {
        d->drop_pending = 1;
        d->confirms = 0;
        d->drop_start_ms = now_ms;
        d->last_confirm_ms = now_ms;
        if (effective_out) *effective_out = 1;
        return BmAcDebouncePending;
    }
    if (now_ms >= d->last_confirm_ms && now_ms - d->last_confirm_ms >= SHENG_AC_DEBOUNCE_MIN_STEP_MS) {
        d->confirms++;
        d->last_confirm_ms = now_ms;
    }
    if (d->confirms >= SHENG_AC_DEBOUNCE_CONFIRMS) {
        d->effective = 0;
        d->confirms = 0;
        d->drop_pending = 0;
        d->drop_start_ms = 0;
        d->last_confirm_ms = 0;
        if (effective_out) *effective_out = 0;
        return BmAcDebounceStable;
    }
    if (effective_out) *effective_out = 1;
    return BmAcDebouncePending;
}

int sheng_battmgr_power_change(int *last_external, int external_known, int external)
{
    if (!external_known) return BmPowerSame;
    const int now = external != 0, before = *last_external;
    *last_external = now;
    if (before < 0 || before == now) return BmPowerSame;
    return now ? BmPowerConnected : BmPowerDisconnected;
}

int sheng_battmgr_root_ac_sync(int *root_ac_sent, int external_known, int external, int has_root)
{
    if (!external_known || !has_root) return 0;
    const int now = external != 0;
    if (*root_ac_sent == now) return 0;
    *root_ac_sent = now;
    return 1;
}

int sheng_battmgr_should_request_user_active(int power_change, int wake_on_ac, int panel_off)
{
    if (power_change == BmPowerSame) return 0;
    if (!wake_on_ac && panel_off) return 0;
    return 1;
}

uint32_t sheng_battmgr_adapter_power_tier(int adapter_watts)
{
    if (adapter_watts <= 0) return 0u;
    if (adapter_watts <= 7) return 1u;
    return 2u;
}

int sheng_battmgr_adapter_nominal_mv(int raw_mv)
{
    if (raw_mv <= 0) return 0;
    /* Snap USB Power Delivery 3.0 fixed PDO rails (5V/9V/12V/15V/20V) within +/-10% ADC tolerance. */
    if (raw_mv >= 4400 && raw_mv <= 5600) return 5000;
    if (raw_mv >= 8200 && raw_mv <= 9800) return 9000;
    if (raw_mv >= 11200 && raw_mv <= 12800) return 12000;
    if (raw_mv >= 14200 && raw_mv <= 15800) return 15000;
    if (raw_mv >= 19000 && raw_mv <= 21000) return 20000;
    /* Quantize PPS / Qi intermediate voltages to nearest 500 mV to suppress mV ADC jitter. */
    return (int)((((int64_t)raw_mv + 250) / 500) * 500);
}

int sheng_battmgr_should_notify_status(const ShengBatteryStatusKey *prev,
                                       const ShengBatteryStatusKey *cur,
                                       int has_prev,
                                       uint64_t now_ms,
                                       uint64_t last_notify_ms,
                                       uint64_t heartbeat_ms)
{
    if (!cur) return 0;
    if (!has_prev || !prev) return 1;
    if (prev->percent != cur->percent ||
        prev->external != cur->external ||
        prev->charging != cur->charging ||
        prev->fully_charged != cur->fully_charged ||
        prev->charge_inhibited != cur->charge_inhibited ||
        prev->warn != cur->warn ||
        prev->critical != cur->critical ||
        prev->health_good != cur->health_good ||
        prev->adapter_family != cur->adapter_family ||
        prev->adapter_watts != cur->adapter_watts ||
        prev->adapter_nom_mv != cur->adapter_nom_mv ||
        prev->adapter_ma != cur->adapter_ma ||
        prev->ac_pending_drop != cur->ac_pending_drop) {
        return 1;
    }
    if (now_ms >= last_notify_ms && now_ms - last_notify_ms >= heartbeat_ms) {
        return 1;
    }
    return 0;
}
