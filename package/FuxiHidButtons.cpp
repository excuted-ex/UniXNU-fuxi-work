// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native in-kernel IOHIDEventService subclass for Xiaomi 13 (fuxi) hardware buttons
// (Power / Volume Up / Volume Down), matching Apple's AppleM68Buttons kernel path:
// registers an independent Built-In Consumer Control (0x0c/0x01) IOHIDEventService and
// dispatches hardware button edges directly via dispatchKeyboardEvent(), bypassing
// virtual IOHIDDevice report descriptors and the touch digitizer's IOHIDEventDriver.
#define _IOKIT_IOHIDEVENT_H
#include <IOKit/hid/IOHIDEventService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>

static_assert(sizeof(IOHIDEventService) == 0xc8, "V57AP 24A446 IOHIDEventService instance size");

extern "C" {
void fuxi_buttons_set_sink(void (*sink)(void *, uint32_t), void *context);
volatile uint32_t fuxi_buttons_hid_events;
volatile uint32_t fuxi_buttons_wake_pulses;
}

class FuxiHidButtons;
static FuxiHidButtons *volatile gHidButtonsInstance = nullptr;

namespace {
constexpr uint32_t kUsagePageConsumer = 0x0cu;
constexpr uint32_t kUsageConsumerControl = 0x01u;
constexpr uint32_t kUsagePower = 0x30u;
constexpr uint32_t kUsageVolumeUp = 0xe9u;
constexpr uint32_t kUsageVolumeDown = 0xeau;

constexpr uint32_t kMaskPower = 1u << 1;
constexpr uint32_t kMaskVolumeUp = 1u << 2;
constexpr uint32_t kMaskVolumeDown = 1u << 3;
}  // namespace

class FuxiHidButtons : public IOHIDEventService {
    OSDeclareDefaultStructors(FuxiHidButtons)
    IOWorkLoop *buttonLoop = nullptr;
    OSString *transportStr = nullptr;
    OSString *manufacturerStr = nullptr;
    OSString *productStr = nullptr;
    uint32_t lastMask = 0;

    static void buttonNotify(void *context, uint32_t mask) {
        FuxiHidButtons *self = static_cast<FuxiHidButtons *>(context);
        if (self && self->buttonLoop) {
            self->buttonLoop->runAction(
                &FuxiHidButtons::buttonAction, self,
                reinterpret_cast<void *>(static_cast<uintptr_t>(mask)));
        }
    }

    static IOReturn buttonAction(OSObject *owner, void *arg0, void *, void *, void *) {
        FuxiHidButtons *self = OSDynamicCast(FuxiHidButtons, owner);
        if (!self) return kIOReturnSuccess;
        const uint32_t next = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg0)) &
                              (kMaskPower | kMaskVolumeUp | kMaskVolumeDown);
        const uint32_t changed = next ^ self->lastMask;
        if (!changed) return kIOReturnSuccess;
        self->lastMask = next;
        const AbsoluteTime ts = mach_absolute_time();
        static const struct {
            uint32_t bit;
            uint32_t usage;
        } kButtons[] = {
            {kMaskPower, kUsagePower},
            {kMaskVolumeUp, kUsageVolumeUp},
            {kMaskVolumeDown, kUsageVolumeDown},
        };
        for (const auto &entry : kButtons) {
            if (changed & entry.bit) {
                const UInt32 down = (next & entry.bit) ? 1u : 0u;
                self->dispatchKeyboardEvent(ts, kUsagePageConsumer, entry.usage, down, 0);
                fuxi_buttons_hid_events = fuxi_buttons_hid_events + 1;
            }
        }
        return kIOReturnSuccess;
    }

    static IOReturn wakePulseEdge(OSObject *owner, void *arg0, void *, void *, void *) {
        FuxiHidButtons *self = OSDynamicCast(FuxiHidButtons, owner);
        if (!self) return kIOReturnError;
        const UInt32 down = static_cast<UInt32>(reinterpret_cast<uintptr_t>(arg0)) ? 1u : 0u;
        if (self->lastMask & kMaskPower) return kIOReturnBusy;
        const AbsoluteTime ts = mach_absolute_time();
        self->dispatchKeyboardEvent(ts, kUsagePageConsumer, kUsagePower, down, 0);
        fuxi_buttons_hid_events = fuxi_buttons_hid_events + 1;
        return kIOReturnSuccess;
    }

public:
    bool emitWakePulse() {
        if (!buttonLoop) return false;
        if (buttonLoop->runAction(&FuxiHidButtons::wakePulseEdge, this, reinterpret_cast<void *>(1)) != kIOReturnSuccess) {
            return false;
        }
        IOSleep(25);
        buttonLoop->runAction(&FuxiHidButtons::wakePulseEdge, this, reinterpret_cast<void *>(0));
        fuxi_buttons_wake_pulses = fuxi_buttons_wake_pulses + 1;
        return true;
    }
    IOWorkLoop *getWorkLoop() const override { return buttonLoop; }

    bool handleStart(IOService *provider) override {
        if (!IOHIDEventService::handleStart(provider)) return false;
        buttonLoop = IOWorkLoop::workLoop();
        transportStr = OSString::withCString("SPI");
        manufacturerStr = OSString::withCString("Xiaomi");
        productStr = OSString::withCString("Fuxi Hardware Buttons");
        if (!buttonLoop || !transportStr || !manufacturerStr || !productStr) return false;
        // Built-In must be published before IOHIDEventService::start() checks HIDRM state.
        setProperty("Built-In", kOSBooleanTrue);
        return true;
    }

    void handleStop(IOService *provider) override {
        __atomic_store_n(&gHidButtonsInstance, nullptr, __ATOMIC_RELEASE);
        fuxi_buttons_set_sink(nullptr, nullptr);
        IOHIDEventService::handleStop(provider);
    }

    bool start(IOService *provider) override {
        if (!IOHIDEventService::start(provider)) return false;
        __atomic_store_n(&gHidButtonsInstance, this, __ATOMIC_RELEASE);
        fuxi_buttons_set_sink(&FuxiHidButtons::buttonNotify, this);
        return true;
    }

    OSString *getTransport() override { return transportStr; }
    OSString *getManufacturer() override { return manufacturerStr; }
    OSString *getProduct() override { return productStr; }
    UInt32 getPrimaryUsagePage() override { return kUsagePageConsumer; }
    UInt32 getPrimaryUsage() override { return kUsageConsumerControl; }

    void free() override {
        OSSafeReleaseNULL(productStr);
        OSSafeReleaseNULL(manufacturerStr);
        OSSafeReleaseNULL(transportStr);
        OSSafeReleaseNULL(buttonLoop);
        IOHIDEventService::free();
    }
};

OSDefineMetaClassAndStructors(FuxiHidButtons, IOHIDEventService)

extern "C" IOService *fuxi_hid_buttons_allocate(void) {
    return new FuxiHidButtons;
}

extern "C" void fuxi_hid_send_wake_pulse(void) {
    FuxiHidButtons *inst = __atomic_load_n(&gHidButtonsInstance, __ATOMIC_ACQUIRE);
    if (inst) {
        (void)inst->emitWakePulse();
    }
}
