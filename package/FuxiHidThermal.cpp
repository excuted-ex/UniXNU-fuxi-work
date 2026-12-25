// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-kernel read-only IOHIDEventService temperature sensors for Xiaomi 13 (fuxi) V57AP
// thermalmonitord, backed by live SM8550 PMK8550 xo_therm and TSENS readings (ThermalProbe.cpp).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/hid/IOHIDEventService.h>
#include <IOKit/hid/IOHIDEvent.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include "ThermalProbe.h"
#include "FuxiHidThermal.h"

static_assert(sizeof(IOHIDEventService) == 0xc8, "V57AP 24A446 IOHIDEventService instance size");

extern "C" {
extern volatile int32_t native_fuxi_xo_mc;
extern volatile int32_t native_thermal_mc[THERMAL_CONTROLLERS][THERMAL_SENSORS];
extern volatile int32_t native_thermal_now[THERMAL_GROUPS];
}

class FuxiHidThermal : public IOHIDEventService {
    OSDeclareDefaultStructors(FuxiHidThermal)

    unsigned sensorIndex = 0;
    uint32_t locationId = 0;
    IOWorkLoop *workLoop = nullptr;
    OSString *transportStr = nullptr;
    OSString *manufacturerStr = nullptr;
    OSString *productStr = nullptr;

    int32_t sampleMilliC() const {
        const int32_t xoMc = __atomic_load_n(&native_fuxi_xo_mc, __ATOMIC_RELAXED);
        const int32_t memMc = __atomic_load_n(&native_thermal_mc[1][9], __ATOMIC_RELAXED);
        const int32_t otherMc = __atomic_load_n(&native_thermal_now[THERMAL_GROUP_OTHER], __ATOMIC_RELAXED);
        return fuxi_hid_thermal_select_mc(sensorIndex, xoMc, memMc, otherMc, THERMAL_NONE);
    }

public:
    void selectSensor(unsigned index) { sensorIndex = index; }

    IOWorkLoop *getWorkLoop() const override { return workLoop; }

    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        const FuxiHidThermalSpec *spec = fuxi_hid_thermal_spec(sensorIndex);
        if (!spec) return false;
        locationId = spec->location_id;
        workLoop = IOWorkLoop::workLoop();
        transportStr = OSString::withCString("TSENS");
        manufacturerStr = OSString::withCString("Qualcomm");
        productStr = OSString::withCString(spec->product);
        if (!workLoop || !transportStr || !manufacturerStr || !productStr) return false;

        // Publish Built-In and matching properties before IOHIDEventService::start() checks HIDRM state.
        setProperty("Built-In", kOSBooleanTrue);
        setProperty("HIDServiceSupport", kOSBooleanTrue);
        setProperty("PrimaryUsagePage", static_cast<unsigned long long>(FUXI_HID_THERMAL_USAGE_PAGE), 32);
        setProperty("PrimaryUsage", static_cast<unsigned long long>(FUXI_HID_THERMAL_USAGE), 32);
        setProperty("LocationID", static_cast<unsigned long long>(locationId), 32);
        setProperty("Product", productStr);
        return true;
    }

    OSString *getTransport() override { return transportStr; }
    OSString *getManufacturer() override { return manufacturerStr; }
    OSString *getProduct() override { return productStr; }
    UInt32 getLocationID() override { return locationId; }
    UInt32 getVendorID() override { return 0u; }
    UInt32 getProductID() override { return 0u; }
    UInt32 getPrimaryUsagePage() override { return FUXI_HID_THERMAL_USAGE_PAGE; }
    UInt32 getPrimaryUsage() override { return FUXI_HID_THERMAL_USAGE; }

    IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *, IOOptionBits) override {
        if (type != kIOHIDEventTypeTemperature) return nullptr;
        const int32_t mc = sampleMilliC();
        if (mc == THERMAL_NONE) return nullptr;
        return IOHIDEvent::temperatureEvent(mach_absolute_time(), fuxi_hid_thermal_mc_to_fixed(mc), 0u);
    }

    IOHIDEvent *copyMatchingEvent(OSDictionary *matching) override {
        int hasType = 0;
        uint32_t evType = 0u;
        if (matching) {
            if (OSNumber *typeNum = OSDynamicCast(OSNumber, matching->getObject("EventType"))) {
                hasType = 1;
                evType = typeNum->unsigned32BitValue();
            }
        }
        if (!fuxi_hid_thermal_matching_accepts(hasType, evType)) return nullptr;
        return copyEvent(kIOHIDEventTypeTemperature, nullptr, 0u);
    }

    void free() override {
        OSSafeReleaseNULL(productStr);
        OSSafeReleaseNULL(manufacturerStr);
        OSSafeReleaseNULL(transportStr);
        OSSafeReleaseNULL(workLoop);
        IOHIDEventService::free();
    }
};

OSDefineMetaClassAndStructors(FuxiHidThermal, IOHIDEventService)

extern "C" IOService *fuxi_hid_thermal_allocate(unsigned index) {
    if (!fuxi_hid_thermal_spec(index)) return nullptr;
    auto *svc = new FuxiHidThermal;
    if (svc) svc->selectSensor(index);
    return svc;
}
