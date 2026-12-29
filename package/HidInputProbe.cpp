// SPDX-License-Identifier: BSD-2-Clause-Patent
// Loads com.apple.iokit.IOHIDFamily, registers NativeHidInput (IOHIDDevice subclass), and publishes
// the Built-In / DisplayIntegrated / PrimaryUsagePage(0x0d) / PrimaryUsage(4) digitizer properties
// expected by iOS 27 backboardd.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSKext.h>
#include <libkern/c++/OSUnserialize.h>
#include <libkern/c++/OSSerialize.h>
#include <IOKit/IOCatalogue.h>
#include "ShengQrtr.h"
extern "C" uint32_t sns_hid_personalities(uint32_t mask, char *out, uint32_t capacity);
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_hid_static_init(void) __asm__("__GLOBAL__sub_I_NativeHidInput.cpp");
extern "C" void fuxi_spu_client_static_init(void) __asm__("__GLOBAL__sub_I_FuxiSpuClient.cpp");
extern "C" void fuxi_hid_buttons_static_init(void) __asm__("__GLOBAL__sub_I_FuxiHidButtons.cpp");
extern "C" void fuxi_hid_thermal_static_init(void) __asm__("__GLOBAL__sub_I_FuxiHidThermal.cpp");
extern "C" void qcom_qsh_hid_static_init(void) __asm__("__GLOBAL__sub_I_QcomQshHidService.cpp");
extern "C" IOService *native_hid_input_allocate(void);
extern "C" IOService *native_hid_touch_allocate(void);
extern "C" IOService *qcom_qsh_sensor_device_allocate(int kind);
extern "C" IOService *qcom_qsh_als_hid_allocate(void);
extern "C" void qcom_qsh_stamp_proximity_driver(IOService *proxDevice);
extern "C" IOService *fuxi_hid_buttons_allocate(void);
extern "C" IOService *fuxi_hid_thermal_allocate(unsigned index);
extern "C" void fuxi_buttons_probe(void);
extern "C" void fuxi_sleep_probe(void);   // FuxiSleep.cpp, ArmCpu platform-sleep=1 wake board hook
extern "C" void fuxi_haptics_probe(void); // FuxiHapticsProbe.cpp, PM8550B HAP525_HV LRA (default haptics=1; 0 disables)
extern "C" void fuxi_flash_probe(void);   // FuxiFlashProbe.cpp, PM8550 4-ch MVFLASH LED (default flash=1; 0 disables)
extern "C" void qcom_dsi_backlight_probe(void); // QcomDsiBacklight.cpp, Samsung E6 locked 120 Hz + DCS brightness
extern "C" void sheng_wifi_probe(void);   // WifiProbe.cpp, boot-arg wifi=N (own thread)
extern "C" void sheng_bluetooth_probe(void); // BluetoothProbe.cpp, boot-arg bluetooth=1 (own thread)
extern "C" void sheng_adsp_probe(void);   // AdspProbe.cpp, boot-arg adsp=1 (survey) / adsp=2 (DSP + GLINK)
extern "C" void fuxi_sensors_start(void); // fuxi_sensors.c, SM8550 ADSP/SSC QSH sensors + FastRPC file service
extern "C" void sheng_battery_probe(void); // BatteryProbe.cpp, boot-arg battery=1 or adsp=2
extern "C" void sheng_audio_probe(void);  // AudioProbe.cpp, pure-kernel NativeIOA2Audio + QcomCs35l41Audio
extern "C" void fuxi_camera_probe(void);  // CameraProbe.cpp, pure-kernel FuxiCamera + FuxiVirtualUvc
extern "C" void fuxi_usb_probe(void);     // UsbProbe.cpp, boot-arg usb=1 (native AppleUSBXDCI device stack)
extern "C" void fuxi_modem_probe(void);   // ModemProbe.cpp, boot-arg modem=1 (SDX70 baseband + GNSS LOC)
extern "C" void fuxi_cpufreq_wake(void);  // CpuFreqProbe.cpp: wake governor out of idlePoll immediately on input
extern "C" void fuxi_gpu_dcvs_wake(void); // GpuPowerProbe.cpp: wake GPU DCVS out of idlePoll immediately on touch

// Pure-kernel QRTR bridge exported for drivers/QcomQshSensors/fuxi_sensors.c.
extern "C" {
typedef struct QcomQshQrtrPort QcomQshQrtrPort;
typedef void (*QcomQshQrtrReceive)(void *context, uint32_t node, uint32_t from_port, const uint8_t *data, uint32_t length);
typedef void (*QcomQshQrtrServerNotify)(void *context);

QcomQshQrtrPort *qcom_qsh_qrtr_open_client(QcomQshQrtrReceive receive, void *context) {
    return reinterpret_cast<QcomQshQrtrPort *>(sheng_qrtr_open_client(receive, context));
}
uint32_t qcom_qsh_qrtr_port_number(const QcomQshQrtrPort *port) {
    return sheng_qrtr_port_number(reinterpret_cast<const ShengQrtrPort *>(port));
}
int qcom_qsh_qrtr_send(QcomQshQrtrPort *port, uint32_t node, uint32_t dst_port, const void *data, uint32_t length) {
    return sheng_qrtr_send(reinterpret_cast<ShengQrtrPort *>(port), node, dst_port, data, length);
}
int qcom_qsh_qrtr_find_service(uint32_t service, uint32_t *node, uint32_t *port, uint32_t *instance, uint32_t *generation) {
    return sheng_qrtr_find_service(service, node, port, instance, generation);
}
int qcom_qsh_qrtr_watch(QcomQshQrtrServerNotify notify, void *context) {
    return sheng_qrtr_watch(notify, context);
}
void sheng_touch_charger_changed(int online) {
    (void)online;
}
}

extern "C" {
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
volatile uint32_t native_hid_stage, native_hid_resource_found;
volatile int native_hid_load_status = -1;
volatile int native_hid_matching_load_status = -1;
volatile uint32_t native_hid_class_sizes[5];
volatile int native_hid_input_meta_status = -1;
volatile uint64_t native_hid_input_object;
volatile uint32_t native_hid_input_events[8];
volatile int native_hid_input_results[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
volatile uint32_t native_hid_input_command;
char native_hid_input_registry[512];
char native_hid_input_props[256];
extern volatile uint32_t native_legacy_transfer_calls;
extern volatile uint32_t native_legacy_direct[14];
volatile uint64_t *native_touch_report_ring;
volatile uint32_t native_touch_report_count;

// native_buttons_set_sink is provided by FuxiButtonProbe.cpp (PMIC power/volume keys).

static unsigned autoConfigured, autoFirst, autoCount, autoInterval, autoSent;
static uint64_t autoNext, autoFrequency;
static uint64_t counterNow(void) {uint64_t v; __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(v)); return v;}

bool native_hid_input_requested(void) {
    if (native_legacy_transfer_calls + native_legacy_direct[0] < 2) return false;
    if (!autoConfigured) {
        autoConfigured = 1; autoFirst = 0; autoCount = 1; autoInterval = 20;
        PE_parse_boot_argn("offline-hid-auto-home", &autoFirst, sizeof(autoFirst));
        PE_parse_boot_argn("offline-hid-auto-home-count", &autoCount, sizeof(autoCount));
        PE_parse_boot_argn("offline-hid-auto-home-interval", &autoInterval, sizeof(autoInterval));
        if (autoCount > 8) autoCount = 8;
        if (autoInterval < 5) autoInterval = 5;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(autoFrequency));
        if (autoFirst && autoFrequency) autoNext = counterNow() + (uint64_t)autoFirst * autoFrequency;
    }
    if (autoFirst && autoFrequency && autoSent < autoCount && counterNow() >= autoNext) {
        ++autoSent; autoNext += (uint64_t)autoInterval * autoFrequency; return true;
    }
    if (native_hid_input_command != 1) return false;
    native_hid_input_command = 0;
    return true;
}

static void describeInput(IORegistryEntry *entry, unsigned depth, size_t &used) {
    if (depth > 4 || used >= sizeof(native_hid_input_registry) - 64) return;
    int count = snprintf(native_hid_input_registry + used, sizeof(native_hid_input_registry) - used,
        "%u %s [%s]\n", depth, entry->getName(), entry->getMetaClass()->getClassName());
    if (count <= 0 || (size_t)count >= sizeof(native_hid_input_registry) - used) return;
    used += count;
    OSIterator *it = entry->getChildIterator(gIOServicePlane);
    if (!it) return;
    while (OSObject *child = it->getNextObject()) {
        IORegistryEntry *next = OSDynamicCast(IORegistryEntry, child);
        if (next) describeInput(next, depth + 1, used);
    }
    it->release();
}

static IORegistryEntry *findEventDriver(IORegistryEntry *parent, unsigned depth) {
    if (!depth) return nullptr;
    OSIterator *it = parent->getChildIterator(gIOServicePlane);
    if (!it) return nullptr;
    IORegistryEntry *found = nullptr;
    while (OSObject *child = it->getNextObject()) {
        IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, child);
        if (!entry) continue;
        if (entry->metaCast("IOHIDEventDriver")) {found = entry; break;}
        if ((found = findEventDriver(entry, depth - 1))) break;
    }
    it->release();
    return found;
}

static bool hasDigitizerPair(IORegistryEntry *driver) {
    OSObject *pageValue = driver->copyProperty("PrimaryUsagePage");
    OSObject *usageValue = driver->copyProperty("PrimaryUsage");
    OSNumber *page = OSDynamicCast(OSNumber, pageValue);
    OSNumber *usage = OSDynamicCast(OSNumber, usageValue);
    bool paired = page && usage && page->unsigned32BitValue() == 0x0d && usage->unsigned32BitValue() == 4;
    OSSafeReleaseNULL(usageValue);
    OSSafeReleaseNULL(pageValue);
    return paired;
}

static void publishDigitizer(IORegistryEntry *driver) {
    driver->setProperty("Built-In", kOSBooleanTrue);
    driver->setProperty("DisplayIntegrated", kOSBooleanTrue);
    driver->setProperty("PrimaryUsagePage", (unsigned long long)0x0d, 32);
    driver->setProperty("PrimaryUsage", (unsigned long long)4, 32);
    if (IORegistryEntry *interface = driver->getParentEntry(gIOServicePlane)) {
        interface->setProperty("Built-In", kOSBooleanTrue);
        interface->setProperty("DisplayIntegrated", kOSBooleanTrue);
        interface->setProperty("PrimaryUsagePage", (unsigned long long)0x0d, 32);
        interface->setProperty("PrimaryUsage", (unsigned long long)4, 32);
    }
}

static void digitizerPairGuard(void *context, wait_result_t) {
    IORegistryEntry *device = static_cast<IORegistryEntry *>(context);
    unsigned stopAt = 180000;
    for (unsigned ms = 0; ms < stopAt; ms += 2) {
        if (IORegistryEntry *driver = findEventDriver(device, 4)) {
            if (device->getProperty("Built-In") && !hasDigitizerPair(driver)) {
                publishDigitizer(driver);
                printf("[fuxi-hid] digitizer usage pair (0x0d,4) published on %s at +%u ms\n",
                       driver->getMetaClass()->getClassName(), ms);
            }
            IOService *service = OSDynamicCast(IOService, driver);
            if (stopAt == 180000 && service && (service->getState() & kIOServiceRegisteredState) && ms + 10000 < stopAt)
                stopAt = ms + 10000;
        }
        IOSleep(2);
    }
}

__attribute__((noinline)) void native_hid_live_checkpoint(IOService *device) {
    size_t used = 0;
    native_hid_input_registry[0] = 0;
    describeInput(device, 0, used);
    if (IORegistryEntry *driver = findEventDriver(device, 4)) {
        static IORegistryEntry *publishedFor;
        if (device->getProperty("Built-In") && (publishedFor != driver || !hasDigitizerPair(driver))) {
            publishedFor = driver;
            publishDigitizer(driver);
        }
    }
    __asm__ volatile("" ::: "memory");
}

extern "C" { volatile uint64_t fuxi_last_input_abs; } // read before every flip by fuxi_present_hold (LegacyDisplayProbe.cpp)

void native_hid_input_observed(unsigned event, int result) {
    if (event == 4 || event == 5 || event == 6) fuxi_last_input_abs = mach_absolute_time();
    if (event < 8) {
        native_hid_input_events[event] = native_hid_input_events[event] + 1;
        native_hid_input_results[event] = result;
    }
    if (event == 6) {
        if (native_touch_report_ring) {
            const uint32_t n = native_touch_report_count;
            native_touch_report_ring[n & 65535] = mach_absolute_time();
            native_touch_report_count = n + 1;
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        fuxi_cpufreq_wake();
        fuxi_gpu_dcvs_wake();
    } else if (event == 4 || event == 5) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        fuxi_cpufreq_wake();
    }
}

__attribute__((noinline)) void native_hid_checkpoint(void) {__asm__ volatile("" ::: "memory");}

void native_hid_input_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("offline-hid-input", &enabled, sizeof(enabled)) || enabled != 1) return;
    if (native_hid_stage) return;
    native_hid_stage = 1;
    fuxi_buttons_probe();  // PMIC power/volume keys -> report 2 (buttons=1), see FuxiButtonProbe.cpp
    fuxi_sleep_probe();    // SM8550 ArmCpu platform-sleep=1 board wake sources (buttons + touch), see FuxiSleep.cpp
    fuxi_haptics_probe();  // PM8550B HAP525_HV LRA haptics (default haptics=1; 0 disables), see FuxiHapticsProbe.cpp
    fuxi_flash_probe();    // PM8550 4-ch MVFLASH rear flashlight/torch (default flash=1; 0 disables), see FuxiFlashProbe.cpp
    qcom_dsi_backlight_probe(); // QcomDsiDcsDisplay locked 120 Hz + DCS brightness (backlight=1)
    sheng_wifi_probe();
    sheng_bluetooth_probe(); // WCN7850 GENI UART14 + QcaBluetooth + UART.SK (boot-arg bluetooth=1), see BluetoothProbe.cpp
    sheng_adsp_probe();      // SM8550 ADSP survey (default adsp=1) or DSP+GLINK (adsp=2), see AdspProbe.cpp
    fuxi_sensors_start();    // SM8550 ADSP/SSC QSH sensors (accel, gyro, mag, prox, orient, ALS, compass)
    sheng_battery_probe();   // IOPMPowerSource over PMIC GLINK (adsp=2 or battery=1), see BatteryProbe.cpp
    sheng_audio_probe();     // Pure-kernel NativeIOA2Audio + QcomCs35l41Audio + QcomPmicHaptics, see AudioProbe.cpp
    fuxi_camera_probe();     // Pure-kernel FuxiCamera + FuxiVirtualUvc (cam=1), see CameraProbe.cpp
    fuxi_usb_probe();        // SM8550 DWC3 + AppleUSBXDCI native USB device stack (boot-arg usb=1), see UsbProbe.cpp
    fuxi_modem_probe();      // SDX70 baseband + GNSS LOC (boot-arg modem=1), see ModemProbe.cpp
    native_hid_load_status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
    if (!native_hid_load_status)
        native_hid_matching_load_status = OSKext::loadKextWithIdentifier("com.apple.iokit.IOHIDEventDriver",
            true, false, kOSKextExcludeNone, kOSKextExcludeNone, nullptr);
    native_hid_stage = 2;
    const char *names[] = {"IOHIDUserDevice", "IOHIDEventDriver", "IOHIDEventService", "IOHIDResourceDeviceUserClient", "IOHIDDevice"};
    for (unsigned i = 0; i < 5; ++i) {
        const OSSymbol *name = OSSymbol::withCString(names[i]);
        const OSMetaClass *meta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        if (meta) native_hid_class_sizes[i] = meta->getClassSize();
        OSSafeReleaseNULL(name);
    }
    bool started = false;
    bool btnStarted = false;
    unsigned thermStarted = 0;
    int btnMetaStatus = -1;
    if (native_hid_load_status == 0) {
        if (native_hid_class_sizes[2] == 0xc8) {
            if (void *btnHandle = OSMetaClass::preModLoad(g_kernel_kmod_info.name)) {
                fuxi_hid_buttons_static_init();
                fuxi_hid_thermal_static_init();
                btnMetaStatus = OSMetaClass::postModLoad(btnHandle);
                if (!btnMetaStatus) {
                    IOService *platform = IOService::getPlatform();
                    IOService *buttons = fuxi_hid_buttons_allocate();
                    bool btnValid = buttons && buttons->metaCast("IOHIDEventService") && buttons->init();
                    bool btnAttached = btnValid && platform && buttons->attach(platform);
                    btnStarted = btnAttached && buttons->start(platform);
                    if (!btnStarted && buttons) {
                        if (btnAttached) buttons->detach(platform);
                        OSSafeReleaseNULL(buttons);
                    }
                    for (unsigned t = 0; t < 2u; ++t) {
                        IOService *therm = fuxi_hid_thermal_allocate(t);
                        bool tValid = therm && therm->metaCast("IOHIDEventService") && therm->init();
                        bool tAttached = tValid && platform && therm->attach(platform);
                        if (tAttached && therm->start(platform)) {
                            thermStarted |= 1u << t;
                        } else if (therm) {
                            if (tAttached) therm->detach(platform);
                            OSSafeReleaseNULL(therm);
                        }
                    }
                }
            }
        }
        OSDictionary *match = IOService::serviceMatching("IOHIDResource");
        IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
        native_hid_resource_found = resource != nullptr;
        unsigned sendHome = 0;
        PE_parse_boot_argn("offline-hid-home", &sendHome, sizeof(sendHome));
        if (resource && sendHome == 1 && native_hid_class_sizes[4] == 208) {
            void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
            if (handle) {
                native_hid_static_init();
                fuxi_spu_client_static_init();
                const bool qshReady = native_hid_class_sizes[2] == 0xc8;
                if (qshReady) qcom_qsh_hid_static_init();
                native_hid_input_meta_status = OSMetaClass::postModLoad(handle);
                if (!native_hid_input_meta_status) {
                    IOService *device = native_hid_input_allocate();
                    native_hid_input_object = (uintptr_t)device;
                    bool valid = device && device->metaCast("IOHIDDevice") && device->init();
                    native_hid_input_observed(0, valid ? 0 : kIOReturnError);
                    bool attached = valid && device->attach(resource);
                    native_hid_input_observed(1, attached ? 0 : kIOReturnError);
                    started = attached && device->start(resource);
                    if (!started) {
                        native_hid_input_observed(7, kIOReturnError);
                        if (attached) device->detach(resource);
                        OSSafeReleaseNULL(device);
                        native_hid_input_object = 0;
                    } else {
                        thread_t guard = nullptr;
                        if (kernel_thread_start(digitizerPairGuard, device, &guard) == KERN_SUCCESS)
                            thread_deallocate(guard);
                    }
                    unsigned touchHid = 0, split = 0;
                    PE_parse_boot_argn("touch-split", &split, sizeof(split));
                    if (started && split == 1 && PE_parse_boot_argn("touch-hid", &touchHid, sizeof(touchHid)) && touchHid == 1) {
                        IOService *touch = native_hid_touch_allocate();
                        bool touchStarted = touch && touch->metaCast("IOHIDDevice") && touch->init() &&
                                            touch->attach(resource) && touch->start(resource);
                        if (!touchStarted && touch) {touch->detach(resource); OSSafeReleaseNULL(touch);}
                    }
                    // 100% pure-kernel QSH sensor services (zero userspace sensor daemon):
                    // Accel (0), Gyro (1), Mag (2), Proximity (4), Orientation (6), DeviceMotion/Compass (7)
                    // as QcomQshSensorDevice (IOHIDDevice), plus ALS (3) as QcomQshAlsHidService (IOHIDEventService).
                    if (qshReady) {
                        if (char *xml = (char *)IOMallocData(16384)) {
                            OSString *err = nullptr;
                            OSObject *o = sns_hid_personalities(0xd7u, xml, 16384) ? OSUnserializeXML(xml, &err) : nullptr;
                            OSArray *a = OSDynamicCast(OSArray, o);
                            const bool added = a && gIOCatalogue->addDrivers(a, true);
                            printf("[fuxi-hid] sensor personalities %u added %d %s\n",
                                   a ? a->getCount() : 0, added, err ? err->getCStringNoCopy() : "");
                            OSSafeReleaseNULL(o);
                            OSSafeReleaseNULL(err);
                            IOFreeData(xml, 16384);
                        }
                        IOService *sensorNodes[8] = {};
                        IOService *proxNode = nullptr;
                        unsigned sensorIndex = 0;
                        static const int kSensorKinds[] = {0, 1, 2, 4, 6, 7};
                        unsigned sensorsUp = 0;
                        for (int kind : kSensorKinds) {
                            IOService *s = qcom_qsh_sensor_device_allocate(kind);
                            bool ok = s && s->metaCast("IOHIDDevice") && s->init() && s->attach(resource) && s->start(resource);
                            if (ok) {
                                sensorsUp |= 1u << kind;
                                sensorNodes[sensorIndex++] = s;
                                if (kind == 4) proxNode = s;
                            } else if (s) {
                                s->detach(resource);
                                OSSafeReleaseNULL(s);
                            }
                        }
                        IOService *platform = IOService::getPlatform();
                        IOService *als = qcom_qsh_als_hid_allocate();
                        bool alsOk = als && als->metaCast("IOHIDEventService") && als->init() &&
                                     platform && als->attach(platform) && als->start(platform);
                        if (alsOk) {
                            sensorsUp |= 1u << 3;
                        } else if (als) {
                            if (platform) als->detach(platform);
                            OSSafeReleaseNULL(als);
                        }
                        printf("[fuxi-hid] pure-kernel sensor devices %#x (als=%u)\n", sensorsUp, alsOk ? 1u : 0u);
                        IOSleep(1000);
                        if (proxNode) qcom_qsh_stamp_proximity_driver(proxNode);
                        for (unsigned i = 0; i < sensorIndex; ++i)
                            printf("[fuxi-hid] sensor %u event driver %d\n", i, findEventDriver(sensorNodes[i], 4) != nullptr);
                    }
                }
            }
        }
        OSSafeReleaseNULL(resource);
        OSSafeReleaseNULL(match);
    }
    native_hid_stage = 3;
    printf("[fuxi-hid] load=%d evt=%d res=%u devSize=%u evtSvcSize=%u meta=%d started=%u btnMeta=%d btnStarted=%u therm=%#x\n",
           native_hid_load_status, native_hid_matching_load_status, native_hid_resource_found,
           native_hid_class_sizes[4], native_hid_class_sizes[2], native_hid_input_meta_status,
           started ? 1u : 0u, btnMetaStatus, btnStarted ? 1u : 0u, thermStarted);
    native_hid_checkpoint();
}

int fuxi_sensors_hid_node(const char *name) {
    if (!name || !name[0]) return -1;
    IORegistryEntry *product = IORegistryEntry::fromPath("/product", gIODTPlane);
    if (!product) return -1;
    if (IORegistryEntry *existing = product->childFromPath(name, gIODTPlane)) {
        existing->release();
        product->release();
        return 0;
    }
    IORegistryEntry *node = OSTypeAlloc(IORegistryEntry);
    if (!node) {
        product->release();
        return -1;
    }
    if (!node->init()) {
        node->release();
        product->release();
        return -1;
    }
    node->setName(name, gIODTPlane);
    node->setProperty("device_type", name);
    uint32_t usagePage = 0xff00u;
    node->setProperty("device-usage-page", &usagePage, (unsigned int)sizeof(usagePage));
    uint32_t usage = !strcmp(name, "accel") ? 3u : (!strcmp(name, "gyro") ? 9u : 0u);
    if (usage) node->setProperty("device-usage", &usage, (unsigned int)sizeof(usage));
    const bool ok = node->attachToParent(product, gIODTPlane);
    node->release();
    product->release();
    return ok ? 0 : -1;
}
}
