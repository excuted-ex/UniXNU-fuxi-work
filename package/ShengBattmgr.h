/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PMIC GLINK battery manager codec & snapshot mapping for Xiaomi 13 (fuxi, SM8550). */
#ifndef SHENG_BATTMGR_H
#define SHENG_BATTMGR_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_BATTMGR_OWNER 32778u
#define SHENG_BATTMGR_TYPE_REQUEST 1u
#define SHENG_BATTMGR_TYPE_NOTIFY 2u
#define SHENG_BATTMGR_OP_REQUEST_NOTIFICATION 0x04u
#define SHENG_BATTMGR_OP_NOTIFICATION 0x07u
#define SHENG_BATTMGR_OP_BATTERY_GET 0x30u
#define SHENG_BATTMGR_OP_BATTERY_SET 0x31u
#define SHENG_BATTMGR_OP_USB_GET 0x32u
#define SHENG_BATTMGR_OP_USB_SET 0x33u
#define SHENG_BATTMGR_OP_WLS_GET 0x34u
#define SHENG_BATTMGR_OP_BOARD_GET 0x50u
#define SHENG_BATTMGR_OP_BOARD_SET 0x51u
#define SHENG_BATTMGR_PROP_THERMAL_LEVEL 10u
#define SHENG_BATTMGR_PROP_THERMAL_FCC_LIMIT 11u /* ADSP thermal_fcc_ua ceiling (uA), NOT level count */
#define SHENG_BATTMGR_PROP_THERMAL_LEVEL_MAX SHENG_BATTMGR_PROP_THERMAL_FCC_LIMIT
#define SHENG_BATTMGR_PROP_CHARGE_CURRENT 12u
#define SHENG_BATTMGR_FCC_MIN_UA 300000u
#define SHENG_BATTMGR_FCC_DEFAULT_UA 12200000u /* Xiaomi 13 67 W MiPPS max FCC */
#define SHENG_BATTMGR_SHUTDOWN_MV 3150         /* Official MiCode fuxi shutdown-voltage */
#define SHENG_BATTMGR_THERMAL_MAX_DEFAULT 15u  /* Official fuxi num_thermal_levels = 16 (0..15) */
#define SHENG_BATTMGR_INPUT_SUSPEND 0x2au
#define SHENG_BATTMGR_WLS_THERMAL_LEVEL 0x47u  /* XM_PROP_WLSCHARGE_CONTROL_LIMIT (0..15) */
#define SHENG_BATTMGR_SMART_CHG 0x70u
#define SHENG_SMART_CHG_NAV_ENABLE 0x03u
#define SHENG_SMART_CHG_NAV_DISABLE 0x02u
#define SHENG_SMART_CHG_GLOBAL_ENABLE 0x11u
#define SHENG_SMART_CHG_GLOBAL_DISABLE 0x10u
#define SHENG_BATTMGR_REQUEST_BYTES 24u
#define SHENG_BATTMGR_ENABLE_BYTES 28u
#define SHENG_BATTMGR_CHARGE_LIMIT_MIN 60u
#define SHENG_BATTMGR_CHARGE_LIMIT_MAX 95u
#define SHENG_BATTMGR_CHARGE_LIMIT_HYST 2u
#define SHENG_BATTMGR_SUSPEND_MAX_TRIES 3u
#define SHENG_AC_DEBOUNCE_STEP_MS 500u
#define SHENG_AC_DEBOUNCE_MIN_STEP_MS 450u
#define SHENG_AC_DEBOUNCE_CONFIRMS 2u
#define SHENG_BATTMGR_STATUS_HEARTBEAT_MS 30000u

enum {
    BmStatus, BmPresent, BmCapacity, BmVoltage, BmCurrent, BmTemperature, BmCharge,
    BmUsbOnline, BmUsbType, BmUsbVoltage, BmUsbCurrent,
    BmWlsOnline, BmWlsVoltage, BmWlsCurrent, BmWlsMax,
    BmTimeToEmpty, BmTimeToFull, BmGauge1Remaining, BmGauge1Full, BmFull, BmDesign,
    BmCycles,
    BmUsbAdapter, BmUsbLimit, BmUsbMax, BmChargeType, BmThermalLevel, BmChargeCurrent,
    BmRealType, BmPowerMax, BmPdVerified, BmAuthentic, BmInputSuspend, BmSmartChg,
    BmHealth, BmSoh, BmThermalLevelMax, BmFields
};

typedef struct {
    int32_t value[BmFields];
    uint64_t valid;
    uint64_t charge_known;
    uint8_t cursor, in_flight, enabled, slow_due;
    uint32_t cycles_done, responses, notifications, errors, timeouts, ignored;
    uint32_t refresh_wanted;
    int last_timeout;
    uint32_t sdp_limit_ua;
    int32_t limit_port;
    uint32_t limit_due, limit_in_flight, limit_tries, limit_sets;
    int32_t limit_result;
    uint8_t charge_limit_pct;
    uint8_t charge_suspended_by_us;
    uint8_t charge_limit_faulted;
    uint8_t smart_chg_mode;
    uint8_t smart_chg_applied_pct;
    uint8_t smart_chg_clear_stage;
    int8_t suspend_wanted, suspend_acked, suspend_in_flight;
    uint8_t suspend_tries, suspend_verify_pending;
    uint32_t suspend_in_flight_val;
    uint32_t suspend_sets;
    int32_t suspend_result;
    int8_t thermal_wanted, thermal_acked, thermal_in_flight;
    uint8_t thermal_tries;
    uint32_t thermal_sets;
    int32_t thermal_result;
    int8_t wls_thermal_wanted, wls_thermal_acked, wls_thermal_in_flight;
    uint8_t wls_thermal_tries;
    uint32_t wls_thermal_sets;
    int32_t wls_thermal_result;
    int8_t input_wanted, input_acked, input_in_flight;     /* input_suspend: 1 the phone runs on its battery with the cable in */
    uint8_t input_tries;
    int32_t input_result;
    uint32_t fcc_wanted, fcc_acked, fcc_in_flight;
    uint8_t fcc_tries;
    uint32_t fcc_sets;
    int32_t fcc_result;
} ShengBattmgr;

typedef struct {
    int present, external, usb_online, wireless, charging, charge_inhibited, fully_charged, warn, critical;
    int percent;
    int charge_known;
    int external_known, status_known;
    int voltage_mv, current_ma;
    int temperature, temperature_valid;
    int raw_mah, full_mah, design_mah, cycles;
    int time_to_empty_min, time_to_full_min;
    uint32_t adapter_family;
    int adapter_mv, adapter_ma, adapter_watts;
    int health, health_valid;
    int soh;
    int max_capacity_percent;
    int health_good;
} ShengBatterySnapshot;

typedef struct {
    int8_t effective;
    uint8_t confirms;
    uint8_t drop_pending;
    uint64_t drop_start_ms;
    uint64_t last_confirm_ms;
} ShengAcDebounce;

typedef struct {
    int percent;
    int external;
    int charging;
    int fully_charged;
    int charge_inhibited;
    int warn;
    int critical;
    int health_good;
    uint32_t adapter_family;
    int adapter_watts;
    int adapter_nom_mv;
    int adapter_ma;
    int ac_pending_drop;
} ShengBatteryStatusKey;

enum {BmAcDebounceStable = 0, BmAcDebouncePending = 1};
enum {BmIgnored = 0, BmAnswer = 1, BmCycleDone = 2, BmNotified = 3, BmEnabled = 4};

void sheng_battmgr_init(ShengBattmgr *b);
void sheng_battmgr_set_charge_limit(ShengBattmgr *b, uint32_t limit_pct);
uint32_t sheng_battmgr_thermal_level_max(const ShengBattmgr *b);
void sheng_battmgr_set_thermal_level(ShengBattmgr *b, int level);
void sheng_battmgr_set_wls_thermal_level(ShengBattmgr *b, int level);
/* qti_battery_charger.c input_suspend_store: the charger stops drawing from the cable, or draws from it again. */
void sheng_battmgr_set_input_suspend(ShengBattmgr *b, int on);
void sheng_battmgr_set_fcc_ua(ShengBattmgr *b, uint32_t fcc_ua);
int sheng_battmgr_busy(const ShengBattmgr *b);
uint32_t sheng_battmgr_enable_request(uint8_t out[SHENG_BATTMGR_ENABLE_BYTES]);
void sheng_battmgr_refresh(ShengBattmgr *b, int slow);
uint32_t sheng_battmgr_next(ShengBattmgr *b, uint8_t out[SHENG_BATTMGR_REQUEST_BYTES]);
void sheng_battmgr_timeout(ShengBattmgr *b);
int sheng_battmgr_receive(ShengBattmgr *b, const uint8_t *data, uint32_t length);
void sheng_battmgr_snapshot(const ShengBattmgr *b, ShengBatterySnapshot *s);

int sheng_battmgr_max_capacity_percent(int full_mah, int design_mah);
const char *sheng_battmgr_adapter_description(uint32_t adapter_family);
uint32_t sheng_battmgr_adapter_power_tier(int adapter_watts);
int sheng_battmgr_adapter_nominal_mv(int raw_mv);
int sheng_battmgr_should_notify_status(const ShengBatteryStatusKey *prev,
                                       const ShengBatteryStatusKey *cur,
                                       int has_prev,
                                       uint64_t now_ms,
                                       uint64_t last_notify_ms,
                                       uint64_t heartbeat_ms);

void sheng_battmgr_ac_debounce_init(ShengAcDebounce *d);
int sheng_battmgr_ac_debounce(ShengAcDebounce *d, int external_known, int raw_external,
                              int ucsi_disconnected, uint64_t now_ms, int *effective_out);

enum {BmPowerSame = 0, BmPowerConnected = 1, BmPowerDisconnected = 2};
int sheng_battmgr_power_change(int *last_external, int external_known, int external);
int sheng_battmgr_root_ac_sync(int *root_ac_sent, int external_known, int external, int has_root);
int sheng_battmgr_should_request_user_active(int power_change, int wake_on_ac, int panel_off);

#ifdef __cplusplus
}
#endif
#endif
