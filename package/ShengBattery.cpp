// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi) battery & charging service (boot argument battery=1 or adsp=2, started by BatteryProbe.cpp):
// IOPMPowerSource (AppleSmartBattery) fed by the SM8550 ADSP PMIC GLINK battery manager (ShengBattmgr.c),
// integrated with Xiaomi 13's 10 ADC5 Gen3 board thermistors (FuxiAdc5Therm.h), 67W wired / 50W Qi wireless
// charge thermal controller (ShengChargeThermal.h), AC debounce, MiPPS charge auth (ShengChargeAuth.c),
// and ShengPowerPolicy thermal bypass / charge limit control.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <libkern/crypto/sha2.h>
#include <sys/random.h>
extern "C" {
#include "FuxiAdc5Therm.h"
#include "ShengAdsp.h"
#include "ShengBattmgr.h"
#include "ShengChargeAuth.h"
#include "ShengChargeThermal.h"
#include "ShengPowerPolicy.h"
#include "ThermalProbe.h"
#include "ThermalPolicy.h"
#include "ThermalSkin.h"
}

extern "C" bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *out) __attribute__((weak_import));
extern "C" {volatile uint64_t fuxi_usb_pause_until;}   // mach_continuous_time, 0 for off; BootDiagExport.c
extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern "C" volatile uint32_t sheng_gpu_busy_pm __attribute__((weak_import));
extern "C" volatile int32_t native_fuxi_xo_mc __attribute__((weak_import));
extern "C" volatile int32_t native_fuxi_skin_mc __attribute__((weak_import));
extern "C" { volatile int32_t sheng_battery_ac_connected = -1; }

extern "C" void sheng_touch_charger_changed(int) __attribute__((weak_import));
extern "C" void qcom_dwc3_vbus(int) __attribute__((weak_import));
extern "C" bool qcom_dwc3_usb_host_attached(void) __attribute__((weak_import));
// The USB-C owner (32779) shares PMIC_RTR_ADSP_APPS: QcomDwc3 queries cable state over UCSI.
extern "C" uint32_t qcom_ucsi_start(uint8_t *) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_receive(const uint8_t *, uint32_t, uint8_t *) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_tick(uint8_t *) __attribute__((weak_import));
extern "C" bool qcom_ucsi_polling(void) __attribute__((weak_import));
extern "C" uint32_t qcom_ucsi_request_data_host(uint8_t *) __attribute__((weak_import));
extern "C" int qcom_ucsi_data_host(void) __attribute__((weak_import));
extern "C" bool qcom_ucsi_connection(uint32_t *, uint32_t *) __attribute__((weak_import));
extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));

extern "C" {
extern volatile int32_t native_battery_stats[16];
volatile int32_t native_battery_raw[10];
volatile int32_t native_charger_stats[16];
volatile int32_t native_charger_auth_stats[32];
volatile int32_t native_charge_thermal_stats[16];
}

#define SHENG_BAT_DC __attribute__((section("__DATA_CONST,__const")))

namespace {
IOInterruptEventSource *volatile gBatteryInbox;
constexpr uint32_t kRequestMs = 2000, kRefreshMs = 60000, kRefreshChgMs = 10000, kRefreshChgLowSocMs = 8000,
                   kRefreshChgOffMs = 20000, kXoBattPollMs = 5000, kSlowEvery = 10, kRing = 16, kMessage = 560,
                   kDefaultUcsiDelayMs = 100;
constexpr uint64_t kSpmiCore = 0xc400000, kSpmiObs = 0xc440000, kSpmiChn = 0xc500000, kSpmiCnfg = 0xc42d000;
void adc5DelayUs(void *, uint32_t us) { IODelay(us); }
uint64_t chargeNowMs() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000; }
void chargeRandom(void *bytes, uint32_t count) { read_random(bytes, count); }
void chargeHmac(const uint8_t *key, uint32_t keyBytes, const uint8_t *message, uint32_t bytes, uint8_t digest[32]) {
    uint8_t pad[64], inner[32];
    SHA256_CTX sha;
    for (unsigned i = 0; i < sizeof pad; ++i) pad[i] = (i < keyBytes ? key[i] : 0) ^ 0x36;
    SHA256_Init(&sha); SHA256_Update(&sha, pad, sizeof pad); SHA256_Update(&sha, message, bytes); SHA256_Final(inner, &sha);
    for (unsigned i = 0; i < sizeof pad; ++i) pad[i] ^= 0x36 ^ 0x5c;
    SHA256_Init(&sha); SHA256_Update(&sha, pad, sizeof pad); SHA256_Update(&sha, inner, sizeof inner); SHA256_Final(digest, &sha);
    bzero(pad, sizeof pad); bzero(inner, sizeof inner); bzero(&sha, sizeof sha);
}
const ShengChargeCrypto kChargeCrypto = {chargeRandom, chargeHmac};
}  // namespace

class AppleSmartBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(AppleSmartBattery)
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *request = nullptr, *refresh = nullptr;
    IOInterruptEventSource *inbox = nullptr;
    IOSimpleLock *ringLock = nullptr;
    struct { uint32_t length; uint8_t data[kMessage]; } ring[kRing];
    uint32_t ringHead = 0, ringCount = 0;
    volatile uint32_t channelUp = 0, channelChanged = 0, channelLost = 0;
    bool wasUp = false, published = false;
    int lastExternal = -1;
    uint32_t refreshes = 0;
    ShengBattmgr bm;
    ShengAcDebounce acDebounce;
    IOTimerEventSource *acDebounceTimer = nullptr;
    bool acDebounceArmed = false;
    bool lastChargeFaulted = false, thermalBypassEnabled = true;
    uint8_t lastSmartChgMode = 0, lastSmartChgPct = 0;
    ShengBatteryThermalBypass thermalBypassState = {};
    bool chargeThermalEnabled = true, adc5Probed = false, chargeThermalArmed = false, systemSleeping = false;
    uint8_t adc5ProbeCode = 0;
    IOMemoryMap *adc5ObsMap = nullptr, *adc5WrMap = nullptr;
    struct sheng_adc5_dev adc5Dev = {};
    struct sheng_adc5_board_therms lastBoardTherms = {};
    ShengChargeThermal chargeThermal = {};
    IOTimerEventSource *chargeThermalTimer = nullptr;
    uint64_t lastCtMs = 0;
    uint32_t adc5FaultTotal = 0, ctTicks = 0, chargeThermalPeriodMs = 0;
    uint8_t lastCtProfile = 0xffu, lastCtLevel = 0xffu;
    uint32_t lastCtFccMa = 0xffffffffu;
    ShengBatteryStatusKey lastStatusKey = {};
    bool hasLastStatusKey = false;
    uint64_t lastNotifyMs = 0;
    ShengChargeAuth auth;
    bool chargeAuthEnabled = true;
    bool cableKnown = false, usbDisconnected = false, sawUsbOffline = false;
    bool reauthTriedThisAttach = false;
    uint32_t cableGeneration = 0;
    uint64_t lastReauthMs = 0;
    int bootVoltageMv = 0;
    char serialBuf[24] = {};
    IOTimerEventSource *authTimer = nullptr;
    uint32_t sdpLimit = 0;
    ShengAdspChannel *channel = nullptr;
    IOTimerEventSource *ucsiTimer = nullptr;
    uint8_t ucsiOut[kMessage];
    uint32_t ucsiDelayMs = kDefaultUcsiDelayMs;
    bool ucsiPending = false;
    IONotifier *sleepNotifier = nullptr;
    volatile uint32_t wakePending = 0, sleepPending = 0;

    static IOReturn sleepWake(void *target, void *, natural_t message, IOService *, void *, vm_size_t) {
        AppleSmartBattery *self = static_cast<AppleSmartBattery *>(target);
        if (!self || !self->inbox) return kIOReturnSuccess;
        if (message == kIOMessageSystemWillSleep) {
            __atomic_store_n(&self->sleepPending, 1u, __ATOMIC_RELEASE);
            self->inbox->interruptOccurred(nullptr, nullptr, 0);
        } else if (message == kIOMessageSystemHasPoweredOn) {
            __atomic_store_n(&self->wakePending, 1u, __ATOMIC_RELEASE);
            self->inbox->interruptOccurred(nullptr, nullptr, 0);
        }
        return kIOReturnSuccess;
    }
    void ensureSleepInterest() {
        if (!sleepNotifier && IOService::getPMRootDomain())
            sleepNotifier = registerSleepWakeInterest(&AppleSmartBattery::sleepWake, this, nullptr);
    }

    bool observeCable() {
        uint32_t generation = 0, status = 0;
        if (!qcom_ucsi_connection || !qcom_ucsi_connection(&generation, &status)) return false;
        const uint64_t now = chargeNowMs();
        if (!cableKnown || generation != cableGeneration) {
            cableKnown = true; cableGeneration = generation; usbDisconnected = false;
            reauthTriedThisAttach = false;
            sheng_charge_auth_reconnect(&auth, now);
            authTimer->cancelTimeout();
            sheng_battmgr_refresh(&bm, 1);
        }
        const int connected = ((status >> 19) & 1) && !usbDisconnected;
        const int pd_sink = ((status >> 16) & 7) == 3 && !((status >> 20) & 1);
        const int real_type = ((bm.valid >> BmRealType) & 1u) ? bm.value[BmRealType] : 0;
        const int xm_pd = ((bm.valid >> BmUsbOnline) & 1u) && bm.value[BmUsbOnline] != 0 &&
                          real_type >= 6 && real_type <= 8;
        sheng_charge_auth_observe(&auth, connected, (pd_sink || xm_pd) ? 6 : 5, now);
        return true;
    }

    bool ucsiExplicitlyDisconnected() {
        uint32_t generation = 0, status = 0;
        if (!qcom_ucsi_connection || !qcom_ucsi_connection(&generation, &status)) return false;
        return ((status >> 19) & 1u) == 0;
    }

    void ucsiSend(uint32_t n) {
        if (n) sheng_adsp_send(channel, ucsiOut, n);
        if (qcom_ucsi_polling && qcom_ucsi_polling()) ucsiTimer->setTimeoutMS(20);
    }
    static void ucsiTick(OSObject *owner, IOTimerEventSource *) {
        AppleSmartBattery *self = OSDynamicCast(AppleSmartBattery, owner);
        if (self && self->wasUp && self->ucsiPending) {
            self->ucsiPending = false;
            if (qcom_ucsi_start) self->ucsiSend(qcom_ucsi_start(self->ucsiOut));
            return;
        }
        if (self && self->wasUp && qcom_ucsi_tick) self->ucsiSend(qcom_ucsi_tick(self->ucsiOut));
    }

    static void dspState(void *context, int up) {
        AppleSmartBattery *self = static_cast<AppleSmartBattery *>(context);
        if (!up) __atomic_store_n(&self->channelLost, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&self->channelUp, up ? 1u : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&self->channelChanged, 1u, __ATOMIC_RELEASE);
        self->inbox->interruptOccurred(nullptr, nullptr, 0);
    }
    static void dspReceive(void *context, const uint8_t *data, uint32_t length) {
        AppleSmartBattery *self = static_cast<AppleSmartBattery *>(context);
        IOSimpleLockLock(self->ringLock);
        if (self->ringCount < kRing && length <= kMessage) {
            auto &slot = self->ring[(self->ringHead + self->ringCount) % kRing];
            memcpy(slot.data, data, length);
            slot.length = length;
            self->ringCount++;
        } else {
            native_battery_stats[14] = native_battery_stats[14] + 1;
        }
        IOSimpleLockUnlock(self->ringLock);
        self->inbox->interruptOccurred(nullptr, nullptr, 0);
    }

    static void acDebounceAction(OSObject *owner, IOTimerEventSource *) {
        AppleSmartBattery *self = OSDynamicCast(AppleSmartBattery, owner);
        if (!self) return;
        self->acDebounceArmed = false;
        if (self->wasUp && self->acDebounce.drop_pending) {
            sheng_battmgr_refresh(&self->bm, 0);
            self->pump();
        }
    }

    static bool mapSpmiWindow(IOMemoryMap **mapOut, volatile uint32_t **vaOut, uint64_t base, uint64_t size) {
        IODeviceMemory *mem = IODeviceMemory::withRange(base, size);
        IOMemoryMap *m = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (mem) mem->release();
        if (!m) return false;
        *mapOut = m;
        *vaOut = reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress());
        return *vaOut != nullptr;
    }

    void ensureAdc5() {
        if (adc5Probed || !chargeThermalEnabled) return;
        adc5Probed = true;
        IOMemoryMap *coreMap = nullptr, *cnfgMap = nullptr;
        volatile uint32_t *coreVa = nullptr, *cnfgVa = nullptr;
        if (!mapSpmiWindow(&coreMap, &coreVa, kSpmiCore, 0x3000) ||
            !mapSpmiWindow(&cnfgMap, &cnfgVa, kSpmiCnfg, 0x4000)) {
            adc5ProbeCode = 6u;
            if (coreMap) coreMap->release();
            if (cnfgMap) cnfgMap->release();
            IOLog("fuxi battery: adc5 spmi map failed, using battery temp fallback\n");
            return;
        }
        struct br_arbiter arb = { coreVa, cnfgVa, 0u };
        struct sheng_adc5_found found = {};
        const int findRc = sheng_adc5_find(&arb, &found);
        coreMap->release();
        cnfgMap->release();
        if (findRc != 0) {
            adc5ProbeCode = (uint8_t)findRc;
            IOLog("fuxi battery: adc5 find rc=%d apid=%d owner=%d, using battery temp fallback\n",
                  findRc, found.apid, found.owner);
            return;
        }
        const uint64_t obsBytes = ((uint64_t)BR_OBS_APID_STRIDE * found.apids + 0xfffu) & ~0xfffu;
        volatile uint32_t *obsBase = nullptr, *wrBase = nullptr;
        if (!mapSpmiWindow(&adc5ObsMap, &obsBase, kSpmiObs, obsBytes) ||
            !mapSpmiWindow(&adc5WrMap, &wrBase, kSpmiChn + (uint64_t)BR_CHNL_APID_STRIDE * (uint32_t)found.apid,
                           BR_CHNL_APID_STRIDE)) {
            adc5ProbeCode = 6u;
            OSSafeReleaseNULL(adc5ObsMap);
            OSSafeReleaseNULL(adc5WrMap);
            IOLog("fuxi battery: adc5 channel map failed, using battery temp fallback\n");
            return;
        }
        adc5Dev.obs_ch = obsBase + (BR_OBS_APID_STRIDE * (uint32_t)found.apid) / 4u;
        adc5Dev.wr_ch = wrBase;
        adc5Dev.apid = found.apid;
        adc5Dev.owner = found.owner;
        adc5Dev.ready = 0u;
        const int probeRc = sheng_adc5_probe(&adc5Dev);
        if (probeRc != 0) {
            adc5ProbeCode = 5u;
            adc5Dev.obs_ch = nullptr;
            adc5Dev.wr_ch = nullptr;
            OSSafeReleaseNULL(adc5ObsMap);
            OSSafeReleaseNULL(adc5WrMap);
            IOLog("fuxi battery: adc5 probe rc=%d type=0x%x, using battery temp fallback\n",
                  probeRc, (unsigned)adc5Dev.perph_type);
            return;
        }
        adc5ProbeCode = 0u;
        IOLog("fuxi battery: adc5 ready apid=%d owner=%d type=0x%x\n",
              adc5Dev.apid, adc5Dev.owner, (unsigned)adc5Dev.perph_type);
    }

    uint32_t refreshIntervalMs() const {
        if (lastExternal != 1) return kRefreshMs;
        const bool panelOff = (&native_legacy_panel_off &&
                               __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0);
        if (panelOff) return kRefreshChgOffMs;
        ShengBatterySnapshot s;
        sheng_battmgr_snapshot(&bm, &s);
        if (s.charge_known && s.percent < 15) return kRefreshChgLowSocMs;
        return kRefreshChgMs;
    }

    void recordChargeThermalStats() {
        uint32_t flags = 0u;
        if (chargeThermalEnabled) flags |= 1u << 0;
        if (adc5Dev.ready) flags |= 1u << 1;
        if (chargeThermal.active) flags |= 1u << 2;
        if (chargeThermal.sensor_fallback) flags |= 1u << 3;
        if (chargeThermal.usb_hot) flags |= 1u << 4;
        if (chargeThermal.wls_hot) flags |= 1u << 5;
        flags |= ((uint32_t)chargeThermal.profile & 0x3u) << 8;
        flags |= ((uint32_t)chargeThermal.jeita_tier & 0x3u) << 10;
        flags |= ((uint32_t)chargeThermal.applied_level & 0xfu) << 12;
        flags |= ((uint32_t)adc5ProbeCode & 0xfu) << 16;
        flags |= (lastBoardTherms.valid_mask & 0x3ffu) << 20;
        native_charge_thermal_stats[0] = (int32_t)flags;
        native_charge_thermal_stats[1] = chargeThermal.has_virtual ? chargeThermal.virtual_mc : -999999;
        native_charge_thermal_stats[2] = (lastBoardTherms.valid_mask & SHENG_ADC5_BIT_QUIET) ? lastBoardTherms.quiet_mc : -999999;
        native_charge_thermal_stats[3] = (lastBoardTherms.valid_mask & FUXI_ADC5_BIT_XO) ? lastBoardTherms.xo_mc : -999999;
        native_charge_thermal_stats[4] = (lastBoardTherms.valid_mask & SHENG_ADC5_BIT_WIFI) ? lastBoardTherms.wifi_mc : -999999;
        native_charge_thermal_stats[5] = (lastBoardTherms.valid_mask & SHENG_ADC5_BIT_CHG0) ? lastBoardTherms.charger0_mc : -999999;
        native_charge_thermal_stats[6] = (lastBoardTherms.valid_mask & SHENG_ADC5_BIT_USB) ? lastBoardTherms.usb_mc : -999999;
        const uint32_t ackLvl = bm.thermal_acked >= 0 ? (uint32_t)bm.thermal_acked : 0xffu;
        const uint32_t maxLvl = sheng_battmgr_thermal_level_max(&bm);
        native_charge_thermal_stats[7] = (int32_t)((uint32_t)chargeThermal.applied_level |
                                                   ((ackLvl & 0xffu) << 8) | ((maxLvl & 0xffu) << 16));
        native_charge_thermal_stats[8] = (int32_t)(chargeThermal.applied_fcc_ua / 1000u);
        native_charge_thermal_stats[9] = (int32_t)(bm.fcc_acked / 1000u);
        native_charge_thermal_stats[10] = (int32_t)bm.thermal_sets;
        native_charge_thermal_stats[11] = (int32_t)bm.fcc_sets;
        native_charge_thermal_stats[12] = bm.thermal_result;
        native_charge_thermal_stats[13] = bm.fcc_result;
        native_charge_thermal_stats[14] = (int32_t)adc5FaultTotal;
        native_charge_thermal_stats[15] = (int32_t)ctTicks;
    }

    void clearXoTherm() {
        if (&native_fuxi_xo_mc)
            __atomic_store_n(&native_fuxi_xo_mc, THERMAL_NONE, __ATOMIC_RELEASE);
    }

    // The case temperature the CPU limits follow. Without the board's thermistors it is the battery's temperature.
    void publishSkin(bool boardValid) {
        if (!&native_fuxi_skin_mc) return;
        ShengBatterySnapshot snap = {};
        sheng_battmgr_snapshot(&bm, &snap);
        int32_t skin = THERMAL_NONE;
        if (snap.temperature_valid) {
            const int32_t batteryMc = (int32_t)snap.temperature * 10;
            skin = boardValid ? fuxi_skin_mc(lastBoardTherms.pa1_mc, lastBoardTherms.quiet_mc, lastBoardTherms.charger0_mc,
                                             lastBoardTherms.cpu_mc, batteryMc) : batteryMc;
        }
        __atomic_store_n(&native_fuxi_skin_mc, skin, __ATOMIC_RELEASE);
    }

    uint32_t batteryPollMs() const {
        const uint32_t skinMs = &native_fuxi_skin_mc
            ? fuxi_skin_poll_ms(__atomic_load_n(&native_fuxi_skin_mc, __ATOMIC_ACQUIRE)) : kXoBattPollMs;
        return skinMs < kXoBattPollMs ? skinMs : kXoBattPollMs;
    }

    void pollBatteryXoTherm() {
        ensureAdc5();
        publishSkin(adc5Dev.ready && fuxi_adc5_read_skin_mc(&adc5Dev, &adc5DelayUs, nullptr, &lastBoardTherms) == 0);
        if (!adc5Dev.ready) {
            clearXoTherm();
            return;
        }
        int32_t xoMc = 0;
        if (fuxi_adc5_read_xo_mc(&adc5Dev, &adc5DelayUs, nullptr, &xoMc) == 0) {
            lastBoardTherms.xo_mc = xoMc;
            lastBoardTherms.valid_mask |= FUXI_ADC5_BIT_XO;
            if (&native_fuxi_xo_mc)
                __atomic_store_n(&native_fuxi_xo_mc, xoMc, __ATOMIC_RELEASE);
        } else {
            lastBoardTherms.valid_mask &= ~FUXI_ADC5_BIT_XO;
            adc5FaultTotal++;
            clearXoTherm();
        }
    }

    bool chargeThermalShouldRunPid(bool externalConnected) const {
        if (!externalConnected) return false;
        ShengBatterySnapshot snap = {};
        sheng_battmgr_snapshot(&bm, &snap);
        return !(snap.status_known && snap.fully_charged && !snap.charging);
    }

    void updateChargeThermalTimer(bool fastPoll) {
        if (!chargeThermalTimer) return;
        /* Keep ADC5 polling alive whenever awake so MiCode pmk8550_xo_therm (78/80 C)
         * stays fresh on battery / 100%-idle (5 s) as well as under active charging load (2 s). */
        const bool shouldRun = wasUp && chargeThermalEnabled && !systemSleeping;
        if (shouldRun) {
            const uint32_t period = fastPoll ? SHENG_CT_POLL_MS : batteryPollMs();
            if (!chargeThermalArmed || chargeThermalPeriodMs != period) {
                chargeThermalArmed = true;
                chargeThermalPeriodMs = period;
                chargeThermalTimer->setTimeoutMS(period);
            }
        } else if (chargeThermalArmed) {
            chargeThermalArmed = false;
            chargeThermalPeriodMs = 0;
            chargeThermalTimer->cancelTimeout();
        }
    }

    void stepChargeThermal(bool externalConnected) {
        if (!chargeThermalEnabled || !wasUp) return;
        const uint64_t now = chargeNowMs();
        const uint32_t dtMs = (lastCtMs != 0u && now >= lastCtMs)
                              ? (uint32_t)((now - lastCtMs) > 60000u ? 60000u : (now - lastCtMs))
                              : SHENG_CT_POLL_MS;
        lastCtMs = externalConnected ? now : 0u;

        ShengBatterySnapshot snap = {};
        sheng_battmgr_snapshot(&bm, &snap);

        ShengCtInput in = {};
        in.battery_mc = SHENG_CT_TEMP_NONE;
        in.usb_mc = SHENG_CT_TEMP_NONE;
        in.wls_mc = SHENG_CT_TEMP_NONE;
        in.external = externalConnected ? 1u : 0u;
        in.dt_ms = dtMs;
        in.max_level = sheng_battmgr_thermal_level_max(&bm);

        if (externalConnected) {
            ensureAdc5();
            if (snap.temperature_valid) in.battery_mc = (int32_t)snap.temperature * 10;
            if (adc5Dev.ready) {
                sheng_adc5_read_board_therms(&adc5Dev, &adc5DelayUs, nullptr, &lastBoardTherms);
                adc5FaultTotal += lastBoardTherms.faults;
                if ((lastBoardTherms.valid_mask & SHENG_ADC5_MASK_VIRTUAL) == SHENG_ADC5_MASK_VIRTUAL) {
                    in.quiet_mc = lastBoardTherms.quiet_mc;
                    in.cpu_mc = lastBoardTherms.cpu_mc;
                    in.wifi_mc = lastBoardTherms.wifi_mc;
                    in.charger0_mc = lastBoardTherms.charger0_mc;
                    in.board_valid = 1u;
                }
                if (lastBoardTherms.valid_mask & FUXI_ADC5_BIT_XO) {
                    if (&native_fuxi_xo_mc)
                        __atomic_store_n(&native_fuxi_xo_mc, lastBoardTherms.xo_mc, __ATOMIC_RELEASE);
                } else {
                    clearXoTherm();
                }
                if (lastBoardTherms.valid_mask & SHENG_ADC5_BIT_USB) {
                    in.usb_mc = lastBoardTherms.usb_mc;
                    in.usb_valid = 1u;
                }
                if (lastBoardTherms.valid_mask & FUXI_ADC5_BIT_WLS) {
                    in.wls_mc = lastBoardTherms.wls_mc;
                    in.wls_valid = 1u;
                }
                constexpr uint32_t kSkinBits = FUXI_ADC5_BIT_PA1 | SHENG_ADC5_BIT_QUIET | SHENG_ADC5_BIT_CHG0 | SHENG_ADC5_BIT_CPU;
                publishSkin((lastBoardTherms.valid_mask & kSkinBits) == kSkinBits);
            } else {
                clearXoTherm();
                publishSkin(false);
            }
            const bool panelOff = (&native_legacy_panel_off &&
                                   __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0);
            in.panel_off = panelOff ? 1u : 0u;
            in.gpu_busy_pm = (&sheng_gpu_busy_pm != nullptr)
                             ? __atomic_load_n(&sheng_gpu_busy_pm, __ATOMIC_RELAXED) : 0u;
            ctTicks++;
        } else {
            lastBoardTherms = {};
            pollBatteryXoTherm();
        }

        ShengCtOutput out = {};
        sheng_ct_step(&chargeThermal, &in, &out);
        if (out.write_due) {
            sheng_battmgr_set_thermal_level(&bm, (int)out.thermal_level);
            sheng_battmgr_set_wls_thermal_level(&bm, snap.wireless ? (int)out.thermal_level : 0);
            sheng_battmgr_set_fcc_ua(&bm, out.fcc_ua);
            const uint32_t fccMa = out.fcc_ua / 1000u;
            if (out.profile != lastCtProfile || out.thermal_level != lastCtLevel || fccMa != lastCtFccMa) {
                lastCtProfile = out.profile;
                lastCtLevel = out.thermal_level;
                lastCtFccMa = fccMa;
                IOLog("fuxi battery: charge-thermal prof=%u v=%d lvl=%u fcc=%umA jeita=%u fb=%u wls=%u\n",
                      (unsigned)out.profile, (int)out.virtual_mc, (unsigned)out.thermal_level,
                      (unsigned)fccMa, (unsigned)out.jeita_tier, (unsigned)out.sensor_fallback,
                      (unsigned)(snap.wireless ? 1u : 0u));
            }
        }
        recordChargeThermalStats();
    }

    static void chargeThermalAction(OSObject *owner, IOTimerEventSource *sender) {
        AppleSmartBattery *self = OSDynamicCast(AppleSmartBattery, owner);
        if (!self) return;
        self->chargeThermalArmed = false;
        self->chargeThermalPeriodMs = 0;
        if (!self->wasUp || !self->chargeThermalEnabled || self->systemSleeping)
            return;
        const bool ext = self->lastExternal == 1;
        bool runPid = false;
        if (ext) {
            runPid = self->chargeThermalShouldRunPid(true);
            if (runPid) {
                self->stepChargeThermal(true);
                self->syncChargeLimit();
                self->pump();
            } else {
                self->lastCtMs = 0;
                self->pollBatteryXoTherm();
                self->syncChargeLimit();
                self->pump();
                self->recordChargeThermalStats();
            }
        } else {
            self->pollBatteryXoTherm();
            self->recordChargeThermalStats();
        }
        if (self->wasUp && !self->systemSleeping) {
            const uint32_t period = runPid ? SHENG_CT_POLL_MS : self->batteryPollMs();
            self->chargeThermalArmed = true;
            self->chargeThermalPeriodMs = period;
            sender->setTimeoutMS(period);
        }
    }

    // kern.unixnu_usb_pause: for a measurement on battery with the cable in. It ends with its time or at 30 %.
    bool syncUsbPause() {
        const uint64_t until = __atomic_load_n(&fuxi_usb_pause_until, __ATOMIC_ACQUIRE);
        if (!until && bm.input_wanted < 0) return false;
        ShengBatterySnapshot s;
        sheng_battmgr_snapshot(&bm, &s);
        const bool on = until && mach_continuous_time() < until && (!s.present || s.percent > 30);
        if (!on && until) __atomic_store_n(&fuxi_usb_pause_until, UINT64_C(0), __ATOMIC_RELEASE);
        sheng_battmgr_set_input_suspend(&bm, on ? 1 : 0);
        return true;
    }

    void syncChargeLimit() {
        static const char kModeOff[] SHENG_BAT_DC = "off";
        static const char kModeNav[] SHENG_BAT_DC = "nav";
        static const char kModeGlobal[] SHENG_BAT_DC = "global";
        const uint32_t userLimit = sheng_power_read_charge_limit();
        uint32_t limit = userLimit;
        if (userLimit == 0u) {
            ShengBatterySnapshot s;
            sheng_battmgr_snapshot(&bm, &s);
            int32_t maxSocMc = THERMAL_NONE;
            ShengThermalBoostSnapshot tsnap;
            if (&sheng_thermal_boost_snapshot && sheng_thermal_boost_snapshot(&tsnap)) {
                for (unsigned d = 0; d < 3; ++d) {
                    if (tsnap.cpu_mc[d] != THERMAL_NONE && (maxSocMc == THERMAL_NONE || tsnap.cpu_mc[d] > maxSocMc))
                        maxSocMc = tsnap.cpu_mc[d];
                }
                if (tsnap.gpu_mc != THERMAL_NONE && (maxSocMc == THERMAL_NONE || tsnap.gpu_mc > maxSocMc))
                    maxSocMc = tsnap.gpu_mc;
            }
            const int32_t battTempMc = s.temperature_valid ? (int32_t)s.temperature * 10 : THERMAL_NONE;
            const bool ctFresh = chargeThermalEnabled && chargeThermal.has_virtual &&
                                 !(s.status_known && s.fully_charged && !s.charging);
            const int32_t virtSkinMc = ctFresh ? chargeThermal.virtual_mc : THERMAL_NONE;
            limit = sheng_battery_thermal_bypass_step_v2(
                &thermalBypassState, thermalBypassEnabled ? 1 : 0, userLimit,
                (s.external_known && s.external) ? 1 : 0, s.present ? s.percent : -1,
                maxSocMc, battTempMc, virtSkinMc, chargeNowMs());
        } else {
            thermalBypassState = {};
        }
        sheng_battmgr_set_charge_limit(&bm, limit);
        const uint8_t activeMode = bm.charge_suspended_by_us ? (bm.smart_chg_mode ? bm.smart_chg_mode : 1u) : 0u;
        const uint8_t activePct = bm.charge_suspended_by_us ? bm.smart_chg_applied_pct : 0u;
        const uint32_t rb = ((bm.valid >> BmSmartChg) & 1u) ? (uint32_t)bm.value[BmSmartChg] : 0xffffffffu;
        if (activeMode != lastSmartChgMode || activePct != lastSmartChgPct) {
            lastSmartChgMode = activeMode;
            lastSmartChgPct = activePct;
            const char *mode = activeMode == 2 ? kModeGlobal : activeMode == 1 ? kModeNav : kModeOff;
            IOLog("fuxi battery: smart_chg %s %u%% rb=0x%x\n", mode, (unsigned)activePct, rb);
        }
        const bool faulted = bm.charge_limit_faulted != 0;
        if (faulted && !lastChargeFaulted) {
            IOLog("fuxi battery: smart_chg %u%% fault res=%d rb=0x%x\n",
                  (unsigned)bm.charge_limit_pct, (int)bm.suspend_result, rb);
        }
        lastChargeFaulted = faulted;
    }

    void pump() {
        if (!wasUp) return;
        if (auth.pending || sheng_battmgr_busy(&bm)) return;
        uint8_t out[SHENG_CHARGE_REQUEST_BYTES];
        uint32_t n = sheng_battmgr_next(&bm, out);
        if (!n) {
            if (auth.state == ChargeHostRole) {
                if (&qcom_dwc3_usb_host_attached && qcom_dwc3_usb_host_attached()) {
                    auth.host_ready = -16; /* -EBUSY: never swap data role when attached to Mac/PC USB host */
                } else {
                    auth.host_ready = qcom_ucsi_data_host ? qcom_ucsi_data_host() : -95;
                    if (!auth.host_ready && qcom_ucsi_request_data_host) ucsiSend(qcom_ucsi_request_data_host(ucsiOut));
                }
            }
            n = sheng_charge_auth_next(&auth, chargeNowMs(), out);
        }
        if (!n) {
            const uint32_t delay = sheng_charge_auth_wait_ms(&auth, chargeNowMs());
            if (delay) authTimer->setTimeoutMS(delay);
            return;
        }
        if (sheng_adsp_send(channel, out, n)) native_battery_stats[15] = native_battery_stats[15] + 1;
        request->setTimeoutMS(kRequestMs);
    }

    void number(const char *key, int64_t value, unsigned bits = 32) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSNumber *n = OSNumber::withNumber((unsigned long long)value, bits);
        if (symbol && n) setPSProperty(symbol, n);
        OSSafeReleaseNULL(n); OSSafeReleaseNULL(symbol);
    }
    void text(const char *key, const char *value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSString *str = OSString::withCString(value);
        if (symbol && str) setPSProperty(symbol, str);
        OSSafeReleaseNULL(str); OSSafeReleaseNULL(symbol);
    }
    void flag(const char *key, bool value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        if (symbol) setPSProperty(symbol, value ? kOSBooleanTrue : kOSBooleanFalse);
        OSSafeReleaseNULL(symbol);
    }
    static void dictNumber(OSDictionary *dict, const char *key, int64_t value, unsigned bits = 32) {
        OSNumber *n = OSNumber::withNumber((unsigned long long)value, bits);
        if (n) { dict->setObject(key, n); n->release(); }
    }
    void initSerial() {
        uint64_t h = 14695981039346656037ULL;
        IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
        OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
        if (id && id->getLength() > 0 && id->getBytesNoCopy()) {
            const uint8_t *p = static_cast<const uint8_t *>(id->getBytesNoCopy());
            const unsigned len = id->getLength();
            for (unsigned i = 0; i < len; ++i) { h ^= p[i]; h *= 1099511628211ULL; }
            snprintf(serialBuf, sizeof(serialBuf), "FUXI%012llX", (unsigned long long)(h & 0xffffffffffffULL));
        } else {
            snprintf(serialBuf, sizeof(serialBuf), "FUXIBP4G4500");
        }
        if (chosen) chosen->release();
    }

    void recordRaw() {
        static const int fields[7] = {BmCapacity, BmGauge1Remaining, BmGauge1Full, BmWlsOnline, BmWlsVoltage, BmTemperature, BmCurrent};
        for (unsigned i = 0; i < 7; ++i) native_battery_raw[i] = (bm.valid >> fields[i]) & 1u ? bm.value[fields[i]] : -999999;
        native_battery_raw[7] = (int32_t)(bm.valid & 0xffffffffu);
        native_battery_raw[8] = bm.last_timeout;
        native_battery_raw[9] = (int32_t)(bm.valid >> 32);
        static const int charger[13] = {BmUsbOnline, BmUsbType, BmUsbAdapter, BmRealType, BmUsbLimit, BmUsbMax, BmUsbVoltage, BmUsbCurrent,
                                        BmStatus, BmChargeType, BmThermalLevel, BmChargeCurrent, BmPowerMax};
        static const int milli[13] = {0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 0};
        const int usbOn = ((bm.valid >> BmUsbOnline) & 1u) ? (bm.value[BmUsbOnline] != 0) : -1;
        const int wlsOn = ((bm.valid >> BmWlsOnline) & 1u) ? (bm.value[BmWlsOnline] != 0) : -1;
        if (usbOn >= 0 && qcom_dwc3_vbus) qcom_dwc3_vbus(usbOn);
        if ((usbOn >= 0 || wlsOn >= 0) && sheng_touch_charger_changed)
            sheng_touch_charger_changed((usbOn == 1 || wlsOn == 1) ? 1 : 0);
        for (unsigned i = 0; i < 13; ++i)
            native_charger_stats[i] = (bm.valid >> charger[i]) & 1u ? (milli[i] ? bm.value[charger[i]] / 1000 : bm.value[charger[i]]) : -1;
        static const int bits[4] = {BmAuthentic, BmPdVerified, BmInputSuspend, BmSmartChg};
        uint32_t flags = 0;
        for (unsigned i = 0; i < 4; ++i)
            if ((bm.valid >> bits[i]) & 1u)
                flags |= ((bm.value[bits[i]] != 0) ? (1u << i) : 0u) | (1u << (i + 8));
        flags |= ((uint32_t)bm.charge_limit_pct & 0xffu) << 16;
        if (bm.charge_suspended_by_us) flags |= 1u << 24;
        if (bm.charge_limit_faulted) flags |= 1u << 25;
        flags |= ((uint32_t)bm.smart_chg_mode & 0x3u) << 26;
        if ((bm.valid >> BmSmartChg) & 1u) flags |= ((uint32_t)bm.value[BmSmartChg] & 0xfu) << 28;
        native_charger_stats[13] = (int32_t)flags;
        native_charger_stats[14] = (int32_t)(bm.limit_sets | bm.limit_tries << 8 | (uint32_t)(bm.limit_port & 0xff) << 16);
        native_charger_stats[15] = bm.limit_result;
    }

    void publish() {
        syncChargeLimit();
        ShengBatterySnapshot s;
        sheng_battmgr_snapshot(&bm, &s);
        int debouncedExternal = s.external;
        const int debounceState = sheng_battmgr_ac_debounce(
            &acDebounce, s.external_known, s.external,
            (!s.wireless && ucsiExplicitlyDisconnected()) ? 1 : 0, chargeNowMs(), &debouncedExternal);
        const bool acPendingDrop = debounceState == BmAcDebouncePending;
        if (acPendingDrop) {
            if (!acDebounceArmed && acDebounceTimer) {
                acDebounceArmed = true;
                acDebounceTimer->setTimeoutMS(SHENG_AC_DEBOUNCE_STEP_MS);
            }
            s.external = debouncedExternal;
            if (s.external) { s.warn = 0; s.critical = 0; }
        } else if (acDebounceArmed && acDebounceTimer) {
            acDebounceArmed = false;
            acDebounceTimer->cancelTimeout();
        }
        setBatteryInstalled(s.present);
        if (s.external_known) {
            setExternalConnected(s.external);
            if (!acPendingDrop) setExternalChargeCapable(s.external && !s.charge_inhibited);
            flag("AppleRawExternalConnected", s.external);
            __atomic_store_n(&sheng_battery_ac_connected, s.external ? 1 : 0, __ATOMIC_RELEASE);
            if (sheng_power_policy_set_ac) {
                sheng_power_policy_set_ac(s.external ? 1 : 0);
            } else if (&sheng_pm_settings_mask) {
                if (s.external)
                    __atomic_fetch_or(&sheng_pm_settings_mask, (uint32_t)SHENG_PM_BIT_AC_CONNECTED, __ATOMIC_RELEASE);
                else
                    __atomic_fetch_and(&sheng_pm_settings_mask, ~(uint32_t)SHENG_PM_BIT_AC_CONNECTED, __ATOMIC_RELEASE);
            }
        }
        if (s.external_known && !acPendingDrop) {
            const bool isCharging = s.status_known ? s.charging : (s.external && s.percent < 100);
            setIsCharging(isCharging);
            if (s.status_known) flag("FullyCharged", s.fully_charged);
        }
        setAtWarnLevel(s.warn);
        setAtCriticalLevel(s.critical);
        setCurrentCapacity((unsigned)s.percent);
        setMaxCapacity(100);
        setVoltage((unsigned)(s.voltage_mv > 0 ? s.voltage_mv : 0));
        setAmperage(s.current_ma);
        if (s.cycles > 0 || (s.cycles == 0 && ((bm.valid >> BmCycles) & 1u))) setCycleCount((unsigned)s.cycles);
        const int tte = s.time_to_empty_min >= 0 ? s.time_to_empty_min : 0xffff;
        const int ttf = s.time_to_full_min >= 0 ? s.time_to_full_min : 0xffff;
        if (!acPendingDrop) {
            setTimeRemaining(s.charging ? ttf : tte);
            setAdapterInfo(s.external ? (s.adapter_watts > 0 ? s.adapter_watts : 1) : 0);
        }
        text(kIOPMPSBatteryHealthKey, s.health_good ? "Good" : "Check Battery");
        number("PermanentFailureStatus", 0);
        number("InstantAmperage", s.current_ma);
        if (s.voltage_mv > 0) {
            if (bootVoltageMv <= 0) bootVoltageMv = s.voltage_mv;
            number("AppleRawBatteryVoltage", s.voltage_mv);
            number("BootVoltage", bootVoltageMv);
        }
        number("AvgTimeToEmpty", tte);
        number("AvgTimeToFull", ttf);
        number("BestAdapterIndex", s.external ? 0 : -1);
        clock_sec_t wallSecs = 0;
        clock_nsec_t wallNsecs = 0;
        clock_get_calendar_nanotime(&wallSecs, &wallNsecs);
        if (wallSecs > 0) number("UpdateTime", (int64_t)wallSecs, 64);
        if (s.temperature_valid) {
            number("Temperature", s.temperature);
            number("VirtualTemperature", s.temperature);
        }
        if (s.raw_mah > 0) number("AppleRawCurrentCapacity", s.raw_mah);
        if (s.full_mah > 0) { number("AppleRawMaxCapacity", s.full_mah); number("NominalChargeCapacity", s.full_mah); }
        if (s.design_mah > 0) number("DesignCapacity", s.design_mah);
        const int maxCapPct = s.max_capacity_percent > 0
                              ? s.max_capacity_percent
                              : sheng_battmgr_max_capacity_percent(s.full_mah, s.design_mah);
        if (maxCapPct > 0) number("MaximumCapacityPercent", maxCapPct);
        if (serialBuf[0]) text("Serial", serialBuf);
        if (OSDictionary *batteryData = OSDictionary::withCapacity(12)) {
            if (s.cycles > 0 || (s.cycles == 0 && ((bm.valid >> BmCycles) & 1u))) dictNumber(batteryData, "CycleCount", s.cycles);
            if (s.design_mah > 0) dictNumber(batteryData, "DesignCapacity", s.design_mah);
            if (s.full_mah > 0) {
                dictNumber(batteryData, "FullChargeCapacity", s.full_mah);
                dictNumber(batteryData, "MaxCapacity", s.full_mah);
                dictNumber(batteryData, "NominalChargeCapacity", s.full_mah);
            }
            if (maxCapPct > 0) dictNumber(batteryData, "MaximumCapacityPercent", maxCapPct);
            dictNumber(batteryData, "PermanentFailureStatus", 0);
            dictNumber(batteryData, "StateOfCharge", s.percent);
            if (s.voltage_mv > 0) dictNumber(batteryData, "Voltage", s.voltage_mv);
            dictNumber(batteryData, "Flags", s.charging ? 0 : 0x0080);
            if (serialBuf[0]) {
                OSString *ser = OSString::withCString(serialBuf);
                if (ser) { batteryData->setObject("Serial", ser); ser->release(); }
            }
            const OSSymbol *bdKey = OSSymbol::withCString("BatteryData");
            if (bdKey) setPSProperty(bdKey, batteryData);
            OSSafeReleaseNULL(bdKey);
            batteryData->release();
        }
        const int adapterNomMv = sheng_battmgr_adapter_nominal_mv(s.adapter_mv);
        if (!acPendingDrop) {
            static const char kChargerData[] SHENG_BAT_DC = "ChargerData";
            static const char kIsCharging[] SHENG_BAT_DC = "IsCharging";
            static const char kNotChargingReason[] SHENG_BAT_DC = "NotChargingReason";
            static const char kSlowChargingReason[] SHENG_BAT_DC = "SlowChargingReason";
            if (OSDictionary *cdata = OSDictionary::withCapacity(4)) {
                const uint32_t notChargingReason = (!s.external || s.charging) ? 0u : (s.charge_inhibited ? 0x400000u : 0x1u);
                dictNumber(cdata, kIsCharging, s.charging ? 1u : 0u);
                dictNumber(cdata, kNotChargingReason, notChargingReason);
                dictNumber(cdata, kSlowChargingReason, 0u);
                const OSSymbol *key = OSSymbol::withCString(kChargerData);
                if (key) setPSProperty(key, cdata);
                OSSafeReleaseNULL(key);
                cdata->release();
            }
            if (OSDictionary *adapter = OSDictionary::withCapacity(7)) {
                dictNumber(adapter, kIOPMPSAdapterDetailsFamilyKey, s.adapter_family);
                if (s.external) {
                    dictNumber(adapter, kIOPMPSAdapterDetailsWattsKey, s.adapter_watts);
                    dictNumber(adapter, kIOPMPSAdapterDetailsVoltage, adapterNomMv);
                    dictNumber(adapter, kIOPMPSAdapterDetailsAmperageKey, s.adapter_ma);
                    dictNumber(adapter, "AdapterPowerTier", sheng_battmgr_adapter_power_tier(s.adapter_watts));
                    OSString *desc = OSString::withCString(sheng_battmgr_adapter_description(s.adapter_family));
                    if (desc) { adapter->setObject("Description", desc); desc->release(); }
                }
                const OSSymbol *key = OSSymbol::withCString(kIOPMPSAdapterDetailsKey);
                if (key) setPSProperty(key, adapter);
                OSSafeReleaseNULL(key);
                adapter->release();
            }
        }
        native_battery_stats[1] = s.percent; native_battery_stats[2] = s.voltage_mv; native_battery_stats[3] = s.current_ma;
        native_battery_stats[4] = s.temperature;
        native_battery_stats[5] = s.present | s.external << 1 | s.charging << 2 | s.fully_charged << 3 |
                                  bm.enabled << 4 | s.wireless << 5;
        native_battery_stats[10] = (bm.valid >> BmUsbType) & 1u ? bm.value[BmUsbType] : -1;
        native_battery_stats[11] = s.full_mah; native_battery_stats[12] = s.design_mah; native_battery_stats[13] = s.cycles;
        recordRaw();
        const int change = sheng_battmgr_power_change(&lastExternal, s.external_known, s.external);
        if (chargeThermalEnabled && s.external_known) {
            const bool ext = s.external != 0;
            const bool runPid = ext && !(s.status_known && s.fully_charged && !s.charging);
            if (change == BmPowerDisconnected ||
                (runPid && (change == BmPowerConnected || !chargeThermal.active))) {
                stepChargeThermal(ext);
                syncChargeLimit();
            } else if (ext && !runPid) {
                lastCtMs = 0;
            }
            updateChargeThermalTimer(runPid);
            if (change != BmPowerSame && refresh) refresh->setTimeoutMS(refreshIntervalMs());
        }
        if (!published && !s.charge_known) return;
        if (!published) {
            published = true;
            registerService();
            native_battery_stats[0] = 4;
            printf("[fuxi-battery] published AppleSmartBattery: pct=%d%% mv=%d ma=%d ext=%d(usb=%d wls=%d) chg=%d full=%d cap=%d/%d(%d%%) cyc=%d temp=%d(%d)\n",
                   s.percent, s.voltage_mv, s.current_ma, s.external, s.usb_online, s.wireless, s.charging, s.fully_charged,
                   s.full_mah, s.design_mah, maxCapPct, s.cycles, s.temperature, s.temperature_valid);
        }
        const bool isCharging = s.status_known ? s.charging : (s.external && s.percent < 100);
        const ShengBatteryStatusKey statusKey = {
            s.percent,
            s.external,
            isCharging ? 1 : 0,
            s.status_known ? s.fully_charged : 0,
            s.charge_inhibited,
            s.warn,
            s.critical,
            s.health_good,
            s.adapter_family,
            s.adapter_watts,
            adapterNomMv,
            s.adapter_ma,
            acPendingDrop ? 1 : 0,
        };
        const uint64_t nowMs = chargeNowMs();
        if (sheng_battmgr_should_notify_status(&lastStatusKey, &statusKey,
                                               hasLastStatusKey ? 1 : 0,
                                               nowMs, lastNotifyMs, SHENG_BATTMGR_STATUS_HEARTBEAT_MS)) {
            lastStatusKey = statusKey;
            hasLastStatusKey = true;
            lastNotifyMs = nowMs;
            updateStatus();
        }
    }

    void counters() {
        native_battery_stats[6] = (int32_t)bm.cycles_done;
        native_battery_stats[7] = (int32_t)bm.responses;
        native_battery_stats[8] = (int32_t)(bm.timeouts | bm.errors << 16);
        native_battery_stats[9] = (int32_t)bm.notifications;
        native_battery_stats[14] = (native_battery_stats[14] & 0xffff) | (int32_t)(bm.ignored << 16);
        native_charger_auth_stats[0] = (int32_t)auth.state;
        native_charger_auth_stats[1] = (int32_t)auth.generation;
        native_charger_auth_stats[2] = auth.result; native_charger_auth_stats[3] = auth.last_result;
        native_charger_auth_stats[4] = (int32_t)auth.gauge_verified; native_charger_auth_stats[5] = (int32_t)auth.adapter_verified;
        native_charger_auth_stats[6] = auth.pending ? (int32_t)(auth.opcode | auth.property << 8) : 0;
        native_charger_auth_stats[7] = (int32_t)auth.reads; native_charger_auth_stats[8] = (int32_t)auth.writes;
        native_charger_auth_stats[9] = (int32_t)auth.errors; native_charger_auth_stats[10] = (int32_t)auth.timeouts;
        native_charger_auth_stats[11] = (int32_t)auth.retries; native_charger_auth_stats[12] = auth.host_ready;
        native_charger_auth_stats[13] = (int32_t)auth.diagnostic_valid;
        for (unsigned i = 0; i < ChargeDiagnosticCount; ++i)
            native_charger_auth_stats[14 + i] = (auth.diagnostic_valid >> i) & 1 ? auth.diagnostic[i] : -1;
        recordChargeThermalStats();
    }

    void handle(int result) {
        if (result == BmCycleDone) {
            publish();
            const uint64_t now = chargeNowMs();
            const int usbOn = ((bm.valid >> BmUsbOnline) & 1u) ? bm.value[BmUsbOnline] : -1;
            const int pdVer = ((bm.valid >> BmPdVerified) & 1u) ? bm.value[BmPdVerified] : -1;
            const int realType = ((bm.valid >> BmRealType) & 1u) ? bm.value[BmRealType] : 0;
            const int adapType = ((bm.valid >> BmUsbAdapter) & 1u) ? bm.value[BmUsbAdapter] : 0;
            const int capCenti = ((bm.valid >> BmCapacity) & 1u) ? bm.value[BmCapacity] : -1;
            const int batStatus = ((bm.valid >> BmStatus) & 1u) ? bm.value[BmStatus] : 0;
            const bool isPd = (realType >= 6 && realType <= 8) || (adapType >= 6 && adapType <= 8);
            const bool highSoc = (capCenti >= 9000) || (batStatus == 4);
            const bool vbusCollapsed = ((bm.valid >> BmUsbVoltage) & 1u) && bm.value[BmUsbVoltage] < 500000;
            if (usbOn == 0 && !usbDisconnected && vbusCollapsed) {
                usbDisconnected = true;
                reauthTriedThisAttach = false;
                sheng_charge_auth_observe(&auth, 0, 0, now);
                authTimer->cancelTimeout();
            } else if (usbOn > 0 && isPd && pdVer == 0 && auth.state == ChargeDone && auth.adapter_verified &&
                       !reauthTriedThisAttach && !highSoc &&
                       (lastReauthMs == 0 || now - lastReauthMs >= 10000)) {
                reauthTriedThisAttach = true;
                lastReauthMs = now;
                sheng_charge_auth_reconnect(&auth, now);
                authTimer->cancelTimeout();
                sheng_charge_auth_observe(&auth, 1, 6, now);
            } else if (!observeCable() && usbOn >= 0) {
                int type = adapType;
                if (!type && ((bm.valid >> BmUsbType) & 1u)) type = bm.value[BmUsbType];
                if (type < 6 && realType >= 6 && realType <= 8) type = realType;
                sheng_charge_auth_observe(&auth, usbOn, type, now);
            }
        }
        pump();
        counters();
    }

    static void inboxAction(OSObject *owner, IOInterruptEventSource *, int) {
        AppleSmartBattery *self = OSDynamicCast(AppleSmartBattery, owner);
        if (!self || !self->channel) return;
        if (__atomic_exchange_n(&self->channelChanged, 0u, __ATOMIC_ACQ_REL)) {
            const bool up = __atomic_load_n(&self->channelUp, __ATOMIC_ACQUIRE) != 0;
            if (__atomic_exchange_n(&self->channelLost, 0u, __ATOMIC_ACQ_REL)) {
                self->request->cancelTimeout();
                self->authTimer->cancelTimeout();
                if (self->ucsiTimer) self->ucsiTimer->cancelTimeout();
                self->ucsiPending = false;
                if (self->acDebounceTimer) self->acDebounceTimer->cancelTimeout();
                self->acDebounceArmed = false;
                if (self->chargeThermalTimer) self->chargeThermalTimer->cancelTimeout();
                self->chargeThermalArmed = false;
                self->chargeThermalPeriodMs = 0;
                self->lastCtMs = 0;
                self->hasLastStatusKey = false;
                self->clearXoTherm();
                sheng_ct_init(&self->chargeThermal);
                self->acDebounce.drop_pending = 0; self->acDebounce.confirms = 0;
                self->lastSmartChgMode = self->lastSmartChgPct = 0;
                self->lastChargeFaulted = false;
                sheng_battmgr_init(&self->bm);
                sheng_charge_auth_init(&self->auth, self->chargeAuthEnabled ? &kChargeCrypto : nullptr);
                self->cableKnown = self->usbDisconnected = self->reauthTriedThisAttach = false;
                self->bm.sdp_limit_ua = self->sdpLimit;
                self->wasUp = false;
            }
            const bool before = self->wasUp;
            self->wasUp = up;
            if (up && !before) {
                self->ensureSleepInterest();
                self->syncChargeLimit();
                native_battery_stats[0] = self->published ? 4 : 3;
                uint8_t enable[SHENG_BATTMGR_ENABLE_BYTES];
                sheng_adsp_send(self->channel, enable, sheng_battmgr_enable_request(enable));
                if (qcom_ucsi_start && self->ucsiDelayMs) { self->ucsiPending = true; self->ucsiTimer->setTimeoutMS(self->ucsiDelayMs); }
                else if (qcom_ucsi_start) self->ucsiSend(qcom_ucsi_start(self->ucsiOut));
                sheng_battmgr_refresh(&self->bm, 1);
                self->updateChargeThermalTimer(self->chargeThermalShouldRunPid(self->lastExternal == 1));
                self->pump();
                self->refresh->setTimeoutMS(kRefreshMs);
            }
            if (!up && before) {
                self->request->cancelTimeout(); self->authTimer->cancelTimeout();
                if (self->ucsiTimer) self->ucsiTimer->cancelTimeout();
                self->ucsiPending = false;
                if (self->acDebounceTimer) self->acDebounceTimer->cancelTimeout();
                self->acDebounceArmed = false;
                if (self->chargeThermalTimer) self->chargeThermalTimer->cancelTimeout();
                self->chargeThermalArmed = false;
                self->chargeThermalPeriodMs = 0;
                self->lastCtMs = 0;
                self->hasLastStatusKey = false;
                self->clearXoTherm();
                sheng_ct_init(&self->chargeThermal);
                self->acDebounce.drop_pending = 0; self->acDebounce.confirms = 0;
                self->lastSmartChgMode = self->lastSmartChgPct = 0;
                self->lastChargeFaulted = false;
                sheng_battmgr_init(&self->bm); self->bm.sdp_limit_ua = self->sdpLimit;
                sheng_charge_auth_init(&self->auth, self->chargeAuthEnabled ? &kChargeCrypto : nullptr);
                self->cableKnown = self->usbDisconnected = self->reauthTriedThisAttach = false;
            }
        }
        if (__atomic_exchange_n(&self->sleepPending, 0u, __ATOMIC_ACQ_REL)) {
            self->systemSleeping = true;
            self->clearXoTherm();
            self->updateChargeThermalTimer(false);
        }
        if (__atomic_exchange_n(&self->wakePending, 0u, __ATOMIC_ACQ_REL)) {
            self->systemSleeping = false;
            self->lastCtMs = 0;
            self->hasLastStatusKey = false;
            if (self->wasUp) {
                if (self->auth.state == ChargeDone || self->auth.state == ChargeFailed)
                    self->auth.due_ms = chargeNowMs();
                self->syncChargeLimit();
                sheng_battmgr_refresh(&self->bm, 1);
                self->observeCable();
                self->updateChargeThermalTimer(self->chargeThermalShouldRunPid(self->lastExternal == 1));
                self->pump();
                self->refresh->setTimeoutMS(self->refreshIntervalMs());
            }
        }
        if (self->wasUp) {
            self->syncChargeLimit();
            self->pump();
        }
        for (;;) {
            uint8_t data[kMessage];
            uint32_t length = 0;
            IOSimpleLockLock(self->ringLock);
            if (self->ringCount) {
                auto &slot = self->ring[self->ringHead];
                length = slot.length;
                memcpy(data, slot.data, length);
                self->ringHead = (self->ringHead + 1) % kRing;
                self->ringCount--;
            }
            IOSimpleLockUnlock(self->ringLock);
            if (!length) break;
            if (qcom_ucsi_receive && length >= 4 &&
                (data[0] | data[1] << 8 | data[2] << 16 | (uint32_t)data[3] << 24) == 32779u) {
                self->ucsiSend(qcom_ucsi_receive(data, length, self->ucsiOut));
                self->observeCable();
                self->pump();
                continue;
            }
            if (sheng_charge_auth_receive(&self->auth, data, length, chargeNowMs())) {
                self->request->cancelTimeout();
                if (self->auth.state == ChargeDiagnostics && !self->auth.diagnostic_cursor)
                    sheng_battmgr_refresh(&self->bm, 1);
                self->handle(BmAnswer);
                continue;
            }
            const bool onlineReply = self->bm.in_flight && self->bm.cursor == BmUsbOnline;
            const int result = sheng_battmgr_receive(&self->bm, data, length);
            if (onlineReply && (result == BmAnswer || result == BmCycleDone) && ((self->bm.valid >> BmUsbOnline) & 1u)) {
                if (self->bm.value[BmUsbOnline] != 0) {
                    const bool wasOff = self->usbDisconnected;
                    self->usbDisconnected = false;
                    self->sawUsbOffline = false;
                    if (wasOff) self->observeCable();
                } else {
                    const bool vbusValid = ((self->bm.valid >> BmUsbVoltage) & 1u) != 0;
                    const int32_t vbusUv = vbusValid ? self->bm.value[BmUsbVoltage] : 0;
                    const bool vbusCollapsed = vbusValid && vbusUv < 500000;
                    const bool vbusHigh = vbusValid && vbusUv >= 3500000;
                    if (self->ucsiExplicitlyDisconnected() || vbusCollapsed || (self->sawUsbOffline && !vbusHigh)) {
                        self->usbDisconnected = true;
                        self->reauthTriedThisAttach = false;
                        sheng_charge_auth_observe(&self->auth, 0, 0, chargeNowMs());
                        self->authTimer->cancelTimeout();
                    }
                    self->sawUsbOffline = true;
                }
            }
            if (result == BmAnswer || result == BmCycleDone) self->request->cancelTimeout();
            self->handle(result);
        }
    }
    static void requestAction(OSObject *owner, IOTimerEventSource *) {
        AppleSmartBattery *self = OSDynamicCast(AppleSmartBattery, owner);
        if (!self || !self->wasUp) return;
        if (self->auth.pending) {
            sheng_charge_auth_timeout(&self->auth, chargeNowMs()); self->handle(BmAnswer); return;
        }
        const uint32_t before = self->bm.cycles_done;
        sheng_battmgr_timeout(&self->bm);
        self->handle(self->bm.cycles_done != before ? BmCycleDone : BmAnswer);
    }
    static void refreshAction(OSObject *owner, IOTimerEventSource *sender) {
        AppleSmartBattery *self = OSDynamicCast(AppleSmartBattery, owner);
        if (!self || !self->wasUp) return;
        if (self->wasUp && !self->systemSleeping && self->syncUsbPause()) self->pump();
        self->syncChargeLimit();
        sheng_battmgr_refresh(&self->bm, ++self->refreshes % kSlowEvery == 0);
        self->handle(BmAnswer);
        sender->setTimeoutMS(self->refreshIntervalMs());
    }
    static void authAction(OSObject *owner, IOTimerEventSource *) {
        AppleSmartBattery *self = OSDynamicCast(AppleSmartBattery, owner);
        if (self && self->wasUp) self->handle(BmAnswer);
    }

public:
    bool startBattery() {
        initSerial();
        sheng_battmgr_init(&bm);
        sheng_battmgr_ac_debounce_init(&acDebounce);
        sheng_ct_init(&chargeThermal);
        uint32_t authentication = 1;
        PE_parse_boot_argn("charge-auth", &authentication, sizeof authentication);
        chargeAuthEnabled = authentication != 0;
        static const char kArgThermalBypass[] SHENG_BAT_DC = "battery-thermal-bypass";
        uint32_t thermalBypass = 1;
        PE_parse_boot_argn(kArgThermalBypass, &thermalBypass, sizeof thermalBypass);
        thermalBypassEnabled = thermalBypass != 0;
        static const char kArgChargeThermal[] SHENG_BAT_DC = "charge-thermal";
        uint32_t chargeThermalArg = 1;
        PE_parse_boot_argn(kArgChargeThermal, &chargeThermalArg, sizeof chargeThermalArg);
        chargeThermalEnabled = chargeThermalArg != 0;
        sheng_charge_auth_init(&auth, chargeAuthEnabled ? &kChargeCrypto : nullptr);
        uint32_t ma = 0;
        if (PE_parse_boot_argn("usb-sdp-ma", &ma, sizeof ma)) bm.sdp_limit_ua = ma > 3000 ? 3000000u : ma * 1000u;
        sdpLimit = bm.sdp_limit_ua;
        uint32_t delay = 0;
        if (PE_parse_boot_argn("ucsi-delay", &delay, sizeof delay)) ucsiDelayMs = delay > 600 ? 600000u : delay * 1000u;
        loop = IOWorkLoop::workLoop();
        ringLock = IOSimpleLockAlloc();
        inbox = IOInterruptEventSource::interruptEventSource(this, &AppleSmartBattery::inboxAction);
        request = IOTimerEventSource::timerEventSource(this, &AppleSmartBattery::requestAction);
        refresh = IOTimerEventSource::timerEventSource(this, &AppleSmartBattery::refreshAction);
        ucsiTimer = IOTimerEventSource::timerEventSource(this, &AppleSmartBattery::ucsiTick);
        authTimer = IOTimerEventSource::timerEventSource(this, &AppleSmartBattery::authAction);
        acDebounceTimer = IOTimerEventSource::timerEventSource(this, &AppleSmartBattery::acDebounceAction);
        chargeThermalTimer = IOTimerEventSource::timerEventSource(this, &AppleSmartBattery::chargeThermalAction);
        if (!loop || !ringLock || !inbox || !request || !refresh || !ucsiTimer || !authTimer ||
            !acDebounceTimer || !chargeThermalTimer ||
            loop->addEventSource(inbox) != kIOReturnSuccess ||
            loop->addEventSource(request) != kIOReturnSuccess || loop->addEventSource(refresh) != kIOReturnSuccess ||
            loop->addEventSource(ucsiTimer) != kIOReturnSuccess || loop->addEventSource(authTimer) != kIOReturnSuccess ||
            loop->addEventSource(acDebounceTimer) != kIOReturnSuccess ||
            loop->addEventSource(chargeThermalTimer) != kIOReturnSuccess)
            return false;
        native_battery_stats[0] = 1;
        const ShengAdspClient client = {&AppleSmartBattery::dspState, &AppleSmartBattery::dspReceive};
        channel = sheng_adsp_channel ? sheng_adsp_channel("PMIC_RTR_ADSP_APPS", 1024, 4, 0, &client, this) : nullptr;
        if (!channel) return false;
        native_battery_stats[0] = 2;
        ensureSleepInterest();
        __atomic_store_n(&gBatteryInbox, inbox, __ATOMIC_RELEASE);
        inbox->interruptOccurred(nullptr, nullptr, 0);
        return true;
    }
};
OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource)

extern "C" void sheng_battery_start(void) {
    AppleSmartBattery *battery = OSTypeAlloc(AppleSmartBattery);
    if (!battery || !battery->init() || !battery->attach(IOService::getPlatform())) {
        if (battery) battery->release();
        native_battery_stats[0] = -1;
        return;
    }
    if (!battery->startBattery()) {
        native_battery_stats[0] = native_battery_stats[0] > 0 ? -native_battery_stats[0] - 1 : -1;
        battery->detach(IOService::getPlatform());
        battery->release();
        return;
    }
    battery->release();
}

extern "C" void sheng_battery_charge_limit_refresh(void) {
    IOInterruptEventSource *event = __atomic_load_n(&gBatteryInbox, __ATOMIC_ACQUIRE);
    if (event) event->interruptOccurred(nullptr, nullptr, 0);
}
