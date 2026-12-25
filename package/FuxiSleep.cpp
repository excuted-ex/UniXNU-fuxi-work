// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi, SM8550) platform sleep & idle parity with UniXNU-sheng/package/ShengSleep.cpp.
// Registers PMK8550 power button (PDC pin 1 -> GIC SPI 481, INTID 513), ST FTM5 tap-to-wake touch
// (TLMM GPIO 25 -> GIC SPI 208, INTID 240), and ADSP/QSH raise-to-wake (IPCC SPI 229, INTID 261)
// with ArmCpu (platform-sleep=1), defaults PSCI deep wait to core-level 0x40000004, pings/suspends
// the boot watchdog cleanly, and quiesces OLED display (120 Hz wake restore), GPU, Audio, and Wi-Fi
// across IOPMrootDomain sleep/wake notifications.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
#include "ArmCpuSleep.h"
#include "FuxiTouchBoard.h"
}
#include "ShengPowerPolicy.h"

static_assert(sizeof(armcpu_sleep_board) == 56, "armcpu_sleep_board differs from ArmCpuSleep.h");
static_assert(sizeof(armcpu_sleep_stats) == 48, "armcpu_sleep_stats differs from ArmCpuSleep.h");

extern "C" int armcpu_sleep_register(const struct armcpu_sleep_board *board) __attribute__((weak_import));
extern "C" int armcpu_sleep_register_deep(int (*)(void), void (*)(void)) __attribute__((weak_import));
extern "C" int armcpu_sleep_psci_control(int set, uint32_t value) __attribute__((weak_import));
extern "C" volatile struct armcpu_sleep_stats armcpu_sleep_stats __attribute__((weak_import));

extern "C" int fuxi_buttons_sleep_should_wake(void) __attribute__((weak_import));
extern "C" int fuxi_touch_sleep_should_wake(void) __attribute__((weak_import));
extern "C" int fuxi_sensors_sleep_should_wake(void) __attribute__((weak_import));

extern "C" void qcom_dsi_backlight_display_power(bool on) __attribute__((weak_import));
extern "C" void qcom_pmic_flash_sleep_quiesce(void) __attribute__((weak_import));
extern "C" void qcom_camera_idle(void) __attribute__((weak_import));
extern "C" void sheng_wifi_awdl_sleep_quiesce(void) __attribute__((weak_import));
extern "C" void sheng_wifi_sleep_radio(int sleeping) __attribute__((weak_import));
extern "C" void sheng_bt_sleep_resume(void) __attribute__((weak_import));
extern "C" void boot_reset_watchdog_ping(void) __attribute__((weak_import));
extern "C" int boot_reset_watchdog_sleep_suspend(void) __attribute__((weak_import));
extern "C" void boot_reset_watchdog_sleep_resume(void) __attribute__((weak_import));

// [0] state (0 unused, 1 probing, 2 registered, negative error), [1] prepares, [2] restores,
// [3] button wakes, [4] touch wakes, [5] rejected checks, [6] last wake intid
extern "C" {
volatile int32_t native_sleep_board_stats[7];
// Sheng-compatible sleep stats and sleeping state flag read by ThermalProbe/ThermalLevel/GpuPowerProbe.
volatile int32_t sheng_sleep_stats[8];
volatile uint32_t sheng_system_sleeping;
}

namespace {
constexpr uint32_t kButtonsWakeIntid = 32u + 481u;                     // PMK8550 PON / PM8550 GPIO via PDC pin 1
constexpr uint32_t kTouchWakeIntid   = 32u + FTB_TLMM_SUMMARY_GIC_SPI; // ST FTM5 touch TLMM GPIO 25
constexpr uint32_t kSensorsWakeIntid = 32u + 229u;                     // SM8550 IPCC LPASS/QSH raise-to-wake
constexpr IOOptionBits kWakeEventSource = 0x1;

enum FuxiWakeSource {
    FuxiWakeNone = 0,
    FuxiWakePower = 1,
    FuxiWakeTouch = 2,
    FuxiWakeRaise = 3,
};

volatile int gWakeSource = FuxiWakeNone;

const uint32_t kFuxiWakeSpis[] = {
    kButtonsWakeIntid,
    kTouchWakeIntid,
    kSensorsWakeIntid,
};

void fuxiSleepPrepare(void) {
    gWakeSource = FuxiWakeNone;
    native_sleep_board_stats[1] = native_sleep_board_stats[1] + 1;
    sheng_sleep_stats[1] = sheng_sleep_stats[1] + 1;
}

int fuxiSleepShouldWake(uint32_t intid) {
    if (intid == kButtonsWakeIntid) {
        if (&fuxi_buttons_sleep_should_wake && fuxi_buttons_sleep_should_wake()) {
            gWakeSource = FuxiWakePower;
            native_sleep_board_stats[3] = native_sleep_board_stats[3] + 1;
            native_sleep_board_stats[6] = static_cast<int32_t>(intid);
            sheng_sleep_stats[3] = sheng_sleep_stats[3] + 1;
            return 1;
        }
        native_sleep_board_stats[5] = native_sleep_board_stats[5] + 1;
        return 0;
    }
    if (intid == kTouchWakeIntid) {
        if (&fuxi_touch_sleep_should_wake && fuxi_touch_sleep_should_wake()) {
            gWakeSource = FuxiWakeTouch;
            native_sleep_board_stats[4] = native_sleep_board_stats[4] + 1;
            native_sleep_board_stats[6] = static_cast<int32_t>(intid);
            sheng_sleep_stats[2] = sheng_sleep_stats[2] + 1;
            return 1;
        }
        native_sleep_board_stats[5] = native_sleep_board_stats[5] + 1;
        return 0;
    }
    if (intid == kSensorsWakeIntid) {
        if (&fuxi_sensors_sleep_should_wake && fuxi_sensors_sleep_should_wake()) {
            gWakeSource = FuxiWakeRaise;
            native_sleep_board_stats[6] = static_cast<int32_t>(intid);
            return 1;
        }
        native_sleep_board_stats[5] = native_sleep_board_stats[5] + 1;
        return 0;
    }
    native_sleep_board_stats[5] = native_sleep_board_stats[5] + 1;
    return 0;
}

void fuxiSleepRestore(void) {
    native_sleep_board_stats[2] = native_sleep_board_stats[2] + 1;
}

void fuxiSleepTick(void) {
    if (&boot_reset_watchdog_ping) boot_reset_watchdog_ping();
}

int fuxiTickSuspend(void) {
    return (&boot_reset_watchdog_sleep_suspend) ? boot_reset_watchdog_sleep_suspend() : -1;
}

void fuxiTickResume(void) {
    if (&boot_reset_watchdog_sleep_resume) boot_reset_watchdog_sleep_resume();
}

const struct armcpu_sleep_board kFuxiSleepBoard = {
    .prepare = fuxiSleepPrepare,
    .should_wake = fuxiSleepShouldWake,
    .restore = fuxiSleepRestore,
    .wake_spis = kFuxiWakeSpis,
    .wake_spi_count = sizeof(kFuxiWakeSpis) / sizeof(kFuxiWakeSpis[0]),
    .tick = fuxiSleepTick,
    .tick_s = 10,
};

const char *wakeReasonName(int source) {
    switch (source) {
    case FuxiWakePower: return "fuxi power";
    case FuxiWakeTouch: return "fuxi tap-to-wake";
    case FuxiWakeRaise: return "fuxi raise-to-wake";
    default: return "fuxi wake";
    }
}

IOReturn fuxiSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    IOPMrootDomain *root = IOService::getPMRootDomain();
    switch (message) {
    case kIOMessageSystemWillSleep:
        __atomic_store_n(&sheng_system_sleeping, 1u, __ATOMIC_RELEASE);
        if (&sheng_audio_sleep_quiesce) sheng_audio_sleep_quiesce();
        if (&sheng_bt_sleep_quiesce) sheng_bt_sleep_quiesce();
        if (&sheng_gpu_sleep_quiesce) sheng_gpu_sleep_quiesce();
        if (&sheng_cpufreq_sleep_quiesce) sheng_cpufreq_sleep_quiesce();
        if (&sheng_wifi_awdl_sleep_quiesce) sheng_wifi_awdl_sleep_quiesce();
        if (&sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(1);
        if (&qcom_pmic_flash_sleep_quiesce) qcom_pmic_flash_sleep_quiesce();
        if (&qcom_camera_idle) qcom_camera_idle();
        if (&qcom_dsi_backlight_display_power) qcom_dsi_backlight_display_power(false);
        sheng_sleep_stats[6] = sheng_sleep_stats[6] + 1;
        break;
    case kIOMessageSystemWillNotSleep:
        __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
        if (&qcom_dsi_backlight_display_power) qcom_dsi_backlight_display_power(true);
        if (&sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(0);
        if (&sheng_bt_sleep_resume) sheng_bt_sleep_resume();
        break;
    case kIOMessageSystemWillPowerOn:
        if (root && gWakeSource != FuxiWakeNone)
            root->claimSystemWakeEvent(root, kWakeEventSource, wakeReasonName(gWakeSource));
        break;
    case kIOMessageSystemHasPoweredOn:
        __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
        if (&qcom_dsi_backlight_display_power) qcom_dsi_backlight_display_power(true);
        if (&sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(0);
        if (&sheng_bt_sleep_resume) sheng_bt_sleep_resume();
        sheng_sleep_stats[7] = sheng_sleep_stats[7] + 1;
        if (root && gWakeSource != FuxiWakeNone)
            root->requestUserActive(root, wakeReasonName(gWakeSource));
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}

void fuxiSleepThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "fuxi-sleep");
    int rc = -1;
    for (unsigned tries = 0; tries <= 240; ++tries) {
        rc = armcpu_sleep_register(&kFuxiSleepBoard);
        if (rc == 0) break;
        IOSleep(250);
    }
    sheng_sleep_stats[5] = rc;
    if (rc != 0) {
        native_sleep_board_stats[0] = -3;
        sheng_sleep_stats[0] = -3;
        IOLog("[fuxi-sleep] ArmCpu refused wake sources (%d)\n", rc);
        return;
    }
    if (&armcpu_sleep_register_deep) (void)armcpu_sleep_register_deep(fuxiTickSuspend, fuxiTickResume);
    uint32_t psciArg = 0;
    if (!PE_parse_boot_argn("platform-sleep-psci", &psciArg, sizeof psciArg) && &armcpu_sleep_psci_control)
        (void)armcpu_sleep_psci_control(1, 0x40000004u);

    IONotifier *notifier = nullptr;
    for (unsigned tries = 0; tries <= 240 && !notifier; ++tries) {
        if (IOService::getPMRootDomain()) notifier = registerSleepWakeInterest(fuxiSleepWake, nullptr, nullptr);
        if (!notifier) IOSleep(250);
    }
    native_sleep_board_stats[0] = 2;
    sheng_sleep_stats[0] = notifier ? 2 : -4;
    IOLog("[fuxi-sleep] registered SM8550 platform sleep (wake INTIDs: %u power, %u touch, %u sensors)\n",
          kButtonsWakeIntid, kTouchWakeIntid, kSensorsWakeIntid);
}
}  // namespace

extern "C" void fuxi_sleep_probe(void) {
    if (&sheng_power_policy_probe) sheng_power_policy_probe();
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("platform-sleep", &enabled, sizeof enabled) || enabled != 1 || sheng_sleep_stats[0])
        return;
    native_sleep_board_stats[0] = 1;
    sheng_sleep_stats[0] = 1;
    if (!armcpu_sleep_register) {
        native_sleep_board_stats[0] = -1;
        sheng_sleep_stats[0] = -1;
        return;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(fuxiSleepThread, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        native_sleep_board_stats[0] = -5;
        sheng_sleep_stats[0] = -5;
    }
}
