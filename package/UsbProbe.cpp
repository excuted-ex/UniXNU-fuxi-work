// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi, SM8550) native USB device bring-up worker behind AppleUSBXDCI.
//
// Boot argument:
//   usb=0 : disabled
//   usb=1 : bring up DWC3 + eUSB2 PHY + PM8550B repeater + SMMU identity context,
//           load AppleUSBXDCI & AppleUSBDeviceMux, register QcomDwc3Xdci, and publish.
//   usb=2 : usb=1 + periodic register/SMMU diagnostics (qcom_dwc3_diag(false))
//   usb=3 : usb=2 + one unattended cable-remove/reattach cycle (qcom_dwc3_diag(true))
//
// Safety: refuses to run if qcom-usb-debug is active on the single physical DWC3 port.
#include <IOKit/IOLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <stdint.h>

extern kmod_info_t g_kernel_kmod_info;

extern "C" {
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern void qcom_dwc3_static_init(void) __asm__("__GLOBAL__sub_I_QcomDwc3.cpp");
extern bool qcom_dwc3_bring_up(void);
extern void qcom_dwc3_publish(void);
extern void qcom_dwc3_diag(bool cycle);
extern volatile uint32_t native_usb_stats[54];
}

namespace {
constexpr uint32_t kExpectedXdciSize = 0x2650;

void usbWorker(void *arg, wait_result_t) {
    const unsigned mode = static_cast<unsigned>(reinterpret_cast<uintptr_t>(arg));
    IOSleep(2000);

    if (!qcom_dwc3_bring_up()) {
        printf("[fuxi-usb] bring_up failed st=%d id=0x%x gdsc=0x%x/0x%x smmu=0x%x rep=0x%x rails=0x%x\n",
               (int32_t)native_usb_stats[0], native_usb_stats[1],
               native_usb_stats[5], native_usb_stats[6],
               native_usb_stats[7], native_usb_stats[8], native_usb_stats[9]);
        return;
    }

    const kern_return_t xdciLoad = OSKextLoadKextWithIdentifier("com.apple.driver.AppleUSBXDCI");
    native_usb_stats[21] = (uint32_t)xdciLoad;
    if (xdciLoad != KERN_SUCCESS) {
        native_usb_stats[0] = (uint32_t)-10;
        printf("[fuxi-usb] AppleUSBXDCI load failed kr=0x%x\n", (uint32_t)xdciLoad);
        return;
    }

    const kern_return_t muxLoad = OSKextLoadKextWithIdentifier("com.apple.driver.AppleUSBDeviceMux");

    uint32_t xdciSize = 0;
    if (const OSSymbol *sym = OSSymbol::withCString("AppleUSBXDCI")) {
        if (const OSMetaClass *meta = OSMetaClass::getMetaClassWithName(sym)) {
            xdciSize = meta->getClassSize();
        }
        sym->release();
    }
    if (xdciSize != kExpectedXdciSize) {
        native_usb_stats[0] = (uint32_t)-11;
        printf("[fuxi-usb] AppleUSBXDCI size mismatch got=0x%x want=0x%x\n", xdciSize, kExpectedXdciSize);
        return;
    }

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        native_usb_stats[0] = (uint32_t)-11;
        printf("[fuxi-usb] preModLoad failed\n");
        return;
    }
    qcom_dwc3_static_init();
    const kern_return_t metaStatus = OSMetaClass::postModLoad(handle);
    if (metaStatus != KERN_SUCCESS) {
        native_usb_stats[0] = (uint32_t)-11;
        printf("[fuxi-usb] postModLoad failed kr=0x%x\n", (uint32_t)metaStatus);
        return;
    }

    qcom_dwc3_publish();
    printf("[fuxi-usb] ready st=%d id=0x%x rep=0x%x smmu=0x%x rails=0x%x mux=0x%x start=%u pwr=0x%x on=%u rst=0x%x\n",
           (int32_t)native_usb_stats[0], native_usb_stats[1], native_usb_stats[8],
           native_usb_stats[7], native_usb_stats[9], (uint32_t)muxLoad,
           native_usb_stats[19], native_usb_stats[20], native_usb_stats[12], native_usb_stats[14]);

    if (mode >= 2) {
        qcom_dwc3_diag(mode >= 3);
    }
}
}  // namespace

extern "C" void fuxi_usb_probe(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("usb", &mode, sizeof(mode)) || mode == 0) {
        return;
    }
    unsigned usbDebug = 0;
    if (PE_parse_boot_argn("qcom-usb-debug", &usbDebug, sizeof(usbDebug)) && usbDebug != 0) {
        printf("[fuxi-usb] skipped: qcom-usb-debug=%u owns DWC3\n", usbDebug);
        return;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(usbWorker, reinterpret_cast<void *>((uintptr_t)mode), &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        printf("[fuxi-usb] failed to start worker thread\n");
    }
}
