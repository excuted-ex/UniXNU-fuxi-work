/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure-C specification and conversion helpers for FuxiHidThermal (V57AP thermalmonitord HID).
 *
 * Provenance (live V57AP 24A446 /usr/libexec/thermalmonitord + /System/Library/ThermalMonitor/V57AP-Info.plist):
 *   - HidSensors::createHIDEventSystemObject matches (0xff00, 5), (0xff08, 1), and (0x20, 0x31).
 *   - V57AP-Info.plist declares exactly 2 non-synthetic HID temperature sensors:
 *       [0] matchName="Tarc",          4CharCode='Tarc' (0x54617263), requiresWatchDog=false
 *       [1] matchName="NAND CH0 temp", 4CharCode='TN0n' (0x544e306e), infoOnly=true, requiresWatchDog=false
 *   - Neither sensor feeds hotspots (DieTempHS) or DecisionTreeTable; both are read-only telemetry
 *     backed by real SM8550 PMK8550 xo_therm and TSENS1 mem-thermal readings.
 */
#ifndef FUXI_HID_THERMAL_H
#define FUXI_HID_THERMAL_H

#include <stdint.h>

#define FUXI_HID_THERMAL_USAGE_PAGE         0xff00u /* kHIDPage_AppleVendor */
#define FUXI_HID_THERMAL_USAGE              5u      /* kHIDUsage_AppleVendor_TemperatureSensor */
#define FUXI_HID_EVENT_TYPE_TEMPERATURE     15u     /* kIOHIDEventTypeTemperature */
#define FUXI_HID_THERMAL_SENSOR_COUNT       2u
#define FUXI_HID_THERMAL_MIN_MC             (-40000)
#define FUXI_HID_THERMAL_MAX_MC             150000

typedef struct {
    const char *product;
    uint32_t location_id;
} FuxiHidThermalSpec;

static inline const FuxiHidThermalSpec *fuxi_hid_thermal_spec(unsigned index)
{
    static const FuxiHidThermalSpec kSpecs[FUXI_HID_THERMAL_SENSOR_COUNT] = {
        {"Tarc", 0x54617263u},          /* 'Tarc' */
        {"NAND CH0 temp", 0x544e306eu}, /* 'TN0n' */
    };
    return index < FUXI_HID_THERMAL_SENSOR_COUNT ? &kSpecs[index] : (const FuxiHidThermalSpec *)0;
}

/* Convert millidegrees Celsius to Apple IOFixed (Q16.16 signed degrees Celsius), zero-FP. */
static inline int32_t fuxi_hid_thermal_mc_to_fixed(int32_t mc)
{
    if (mc < FUXI_HID_THERMAL_MIN_MC) mc = FUXI_HID_THERMAL_MIN_MC;
    if (mc > FUXI_HID_THERMAL_MAX_MC) mc = FUXI_HID_THERMAL_MAX_MC;
    return (int32_t)(((int64_t)mc * 65536LL) / 1000LL);
}

/* Pick real SM8550 sensor reading (primary sensor with SM8550 AOSS TSENS fallback). */
static inline int32_t fuxi_hid_thermal_select_mc(unsigned index, int32_t xo_mc, int32_t mem_mc,
                                                 int32_t other_mc, int32_t none_sentinel)
{
    const int32_t primary = (index == 0u) ? xo_mc : ((index == 1u) ? mem_mc : none_sentinel);
    if (primary != none_sentinel) return primary;
    return other_mc;
}

static inline int fuxi_hid_thermal_matching_accepts(int has_event_type, uint32_t event_type)
{
    return (!has_event_type || event_type == FUXI_HID_EVENT_TYPE_TEMPERATURE) ? 1 : 0;
}

#endif
