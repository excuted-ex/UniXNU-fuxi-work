// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-kernel Virtual UVC 1.1 Camera Host Controller for Xiaomi 13 (fuxi, SM8550).
//
// Subclasses stock AppleUSBHostController & AppleUSBHostPort (iOS 27 24A446 V57AP IOUSBHostFamily)
// to present all 4 SM8550 cameras (IMX800 Rear Wide, OV13B10 Rear Ultrawide, S5K3K1 Rear 3.2x Tele,
// and OV32C Front) as standard USB 2.0 High-Speed UVC 1.1 Bulk-IN cameras with multi-resolution
// (720p/1080p @ 30/60 fps, 1600x1200 4:3 @ 30 fps), Method-2 still capture + QcomPmicFlash sync,
// AK7314 VCM AF/MF, optical rear lens switching (CT_ZOOM_ABSOLUTE), AE/anti-banding, WB, and
// Chromatix ISP color mapping — zero userspace HAL or extra daemons.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "OriginalUsbUvcABI.h"
#include "FuxiUvcProto.h"
#include "QcomCameraDarwin.h"

extern kmod_info_t g_kernel_kmod_info;

// Exported compact telemetry for LegacyDisplayProbe.cpp:
// [0] stage, [1] portsCreated, [2] devicesCreated, [3] pipesCreated,
// [4] ctrlReqs, [5] uvcProbeReqs, [6] uvcCommitReqs, [7] bulkFramesSent
extern "C" { volatile uint32_t native_uvc_stats[8]; }

namespace {

using fuxi_uvc::FrameSpec;
using fuxi_uvc::kCamRear;
using fuxi_uvc::kCamFront;
using fuxi_uvc::kCamRearUltra;
using fuxi_uvc::kCamRearTele;
using fuxi_uvc::kCamCount;
using fuxi_uvc::kMaxFrameBytes;
using fuxi_uvc::kHeaderBytes;
using fuxi_uvc::kInterval60Fps;
using fuxi_uvc::UsbSetupPacket;
using fuxi_uvc::UvcProbeCommit;
using fuxi_uvc::UvcStillProbeCommit;

constexpr uint32_t kUsbSpeedHigh   = 2u;
constexpr uint64_t kRetryBackoffNs = 500000000ULL;
constexpr uint32_t kIdleCloseMs    = 500u;
constexpr uint32_t kFrameWait30Ms  = 100u;
constexpr uint32_t kFrameWait60Ms  = 50u;
constexpr uint32_t kWakePollMs     = 500u;

struct CreatePipeArgs {
    const void *endpointDescriptor;
    const void *configurationDescriptor;
    IOService  *device;
    IOService  *interface;
};

static uint64_t nowNanoseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

static uint64_t nowMicroframes()
{
    return nowNanoseconds() / 125000ULL;
}

struct QueuedReq {
    void     *req = nullptr;
    void     *pipe = nullptr;
    uint32_t  camIdx = 0;
    bool      isBulk = false;
};

struct UvcControlState {
    uint8_t  aeMode = 0x08u;          // Aperture Priority (Auto Exposure)
    uint32_t expTime100Us = 100u;     // 10.0 ms default (1x 50Hz step)
    uint8_t  focusAuto = 1u;          // Continuous CDAF enabled
    uint16_t focusAbs = 300u;         // AK7314 DAC [0..1023]
    uint16_t zoomAbs = fuxi_uvc::kZoomDefault; // 100 = 1.0x Wide
    int16_t  brightness = 0;          // [-64..+64]
    uint16_t gainQ8 = 1024u;          // 4.0x Q8 [256..4096]
    uint8_t  powerLineFreq = 1u;      // 1 = 50Hz
    uint8_t  wbAuto = 1u;             // Auto WB enabled
    uint16_t wbTempK = 5000u;         // Manual CCT [2000..8500] K
};

constexpr size_t kMaxQueue = 64;

struct UvcStats {
    uint32_t stage = 0;
    uint32_t portsCreated = 0;
    uint32_t devicesCreated = 0;
    uint32_t pipesCreated = 0;
    uint32_t ctrlReqs = 0;
    uint32_t ctrlDone = 0;
    uint32_t uvcProbeReqs = 0;
    uint32_t uvcCommitReqs = 0;
    uint32_t stillTriggers = 0;
    uint32_t bulkReqs = 0;
    uint32_t bulkFramesSent = 0;
    uint32_t bulkAborts = 0;
    uint32_t streamOpens = 0;
    uint32_t streamCloses = 0;
    IOReturn hcPwrRc = 0;
    IOReturn p0PwrRc = 0;
    IOReturn p0ResetRc = 0;
    IOReturn p1ResetRc = 0;
    IOReturn d0PwrRc = 0;
    IOReturn d1PwrRc = 0;
};

static UvcStats gUvcStats;
static uint32_t gUvcStarted;

static void publishUvcStats()
{
    native_uvc_stats[0] = gUvcStats.stage;
    native_uvc_stats[1] = gUvcStats.portsCreated;
    native_uvc_stats[2] = gUvcStats.devicesCreated;
    native_uvc_stats[3] = gUvcStats.pipesCreated;
    native_uvc_stats[4] = gUvcStats.ctrlReqs;
    native_uvc_stats[5] = gUvcStats.uvcProbeReqs;
    native_uvc_stats[6] = gUvcStats.uvcCommitReqs;
    native_uvc_stats[7] = gUvcStats.bulkFramesSent;
}

static bool camIsProbed(uint32_t camIdx)
{
    QcomCameraInfo info{};
    qcom_camera_get_info(&info);
    if (camIdx == kCamRear)      return info.rear_probed != 0u || info.ultra_probed != 0u || info.tele_probed != 0u;
    if (camIdx == kCamFront)     return info.front_probed != 0u;
    if (camIdx == kCamRearUltra) return info.ultra_probed != 0u;
    if (camIdx == kCamRearTele)  return info.tele_probed != 0u;
    return false;
}

static uint32_t streamIdxForCam(uint32_t camIdx)
{
    return (camIdx == kCamFront) ? 1u : 0u;
}

static QcomCamSensorId sensorIdForCam(uint32_t camIdx, QcomCamSensorId desiredRear)
{
    if (camIdx == kCamFront)     return QCOM_CAM_FRONT;
    if (camIdx == kCamRearUltra) return QCOM_CAM_REAR_ULTRA;
    if (camIdx == kCamRearTele)  return QCOM_CAM_REAR_TELE;
    return desiredRear;
}

static QcomCamModeId modeForCommit(const UvcProbeCommit &c)
{
    const FrameSpec &fs = fuxi_uvc::frameSpecForIndex(c.bFrameIndex);
    if (fs.isStillAspect4x3) return QCOM_CAM_MODE_STILL_4_3_30;
    if (fs.supports60Fps && c.dwFrameInterval <= 200000u) return QCOM_CAM_MODE_VIDEO_16_9_60;
    return QCOM_CAM_MODE_VIDEO_16_9_30;
}

static uint32_t exp100UsToLines(QcomCamSensorId sid, QcomCamModeId mode, uint32_t exp100Us)
{
    const QcomCamSensorModeDesc *md = qcom_cam_sensor_mode_desc(sid, mode);
    if (!md || !md->frame_length_lines || !md->max_fps) return 300u;
    const uint64_t num = static_cast<uint64_t>(exp100Us) * md->frame_length_lines * md->max_fps;
    uint32_t lines = static_cast<uint32_t>(num / 10000ULL);
    if (lines < 16u) lines = 16u;
    if (lines + 48u >= md->frame_length_lines) {
        lines = md->frame_length_lines > 48u ? (md->frame_length_lines - 48u) : 16u;
    }
    return lines;
}

static void fillNeutralBlackYuy2(uint8_t *dst, size_t bytes)
{
    for (size_t i = 0; i + 3u < bytes; i += 4u) {
        dst[i + 0u] = 0x10u;
        dst[i + 1u] = 0x80u;
        dst[i + 2u] = 0x10u;
        dst[i + 3u] = 0x80u;
    }
}

static inline void putLe16(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>(v >> 8);
}

static inline void putLe32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    p[3] = static_cast<uint8_t>(v >> 24);
}

static inline uint16_t getLe16(const uint8_t *p)
{
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

static inline uint32_t getLe32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

} // namespace

class FuxiVirtualUvcPort : public AppleUSBHostPort {
    OSDeclareDefaultStructors(FuxiVirtualUvcPort)
public:
    uint32_t   camIdx = 0;
    bool       powered = true;
    IOService *createdDev = nullptr;

    IOReturn PORT_POWER_OFF() override { powered = false; return kIOReturnSuccess; }
    IOReturn PORT_POWER_ON() override { powered = true; return kIOReturnSuccess; }
    IOReturn PORT_SUSPEND() override { return kIOReturnSuccess; }
    IOReturn PORT_RESUME() override { return kIOReturnSuccess; }
    IOService *PORT_RESET_AND_CREATE_DEVICE(uint32_t options) override {
        IOService *dev = this->PORT_CREATE_DEVICE(options);
        if (dev) createdDev = dev;
        return dev;
    }
    IOReturn PORT_GET_STATUS_GATED(uint32_t &status) override {
        status |= this->PORT_GET_PORT_TYPE();
        if (powered) status |= 0x0300u | 0x1000u;
        return kIOReturnSuccess;
    }
    uint32_t PORT_GET_SPEED() override {
        return powered ? kUsbSpeedHigh : 8u;
    }
};

OSDefineMetaClassAndStructors(FuxiVirtualUvcPort, AppleUSBHostPort)

class FuxiVirtualUvcController : public AppleUSBHostController {
    OSDeclareDefaultStructors(FuxiVirtualUvcController)
    using super = AppleUSBHostController;
public:
    IOLock              *qLock = nullptr;
    QueuedReq            queue[kMaxQueue]{};
    size_t               qCount = 0;
    void                *ctrlDoneQ[kMaxQueue]{};
    size_t               ctrlDoneCnt = 0;
    bool                 ctrlThreadRunning = false;
    bool                 ctrlThreadStop = false;
    UvcProbeCommit       probeState[kCamCount]{};
    UvcProbeCommit       commitState[kCamCount]{};
    UvcStillProbeCommit  stillProbeState[kCamCount]{};
    UvcStillProbeCommit  stillCommitState[kCamCount]{};
    UvcControlState      ctrlState[kCamCount]{};
    bool                 pendingStill[kCamCount]{};
    QcomCamSensorId      desiredRearSensor = QCOM_CAM_REAR_MAIN;
    uint8_t              cfgVal[kCamCount]{};
    IOService           *devByCam[kCamCount]{};
    FuxiVirtualUvcPort  *ports[kCamCount]{};
    uint32_t             portCamMap[kCamCount + 1]{};
    uint32_t             numPorts = 0;
    uint32_t             maxPortsConfig = 2u;
    uint16_t             nextUsbAddr = 0;
    bool                 portsCreatedFlag = false;
    bool                 streamerRunning = false;
    bool                 streamerStop = false;
    uint8_t             *yuy2Buf = nullptr;

    bool init(OSDictionary *dict = nullptr) override {
        if (!super::init(dict)) return false;
        qLock = IOLockAlloc();
        for (uint32_t i = 0; i < kCamCount; ++i) {
            probeState[i] = fuxi_uvc::defaultProbeCommit();
            commitState[i] = fuxi_uvc::defaultProbeCommit();
            stillProbeState[i] = fuxi_uvc::defaultStillProbeCommit();
            stillCommitState[i] = fuxi_uvc::defaultStillProbeCommit();
            ctrlState[i] = UvcControlState{};
        }
        return qLock != nullptr;
    }

    bool start(IOService *provider) override {
        if (!super::start(provider)) return false;
        if (!ctrlThreadRunning) {
            ctrlThreadRunning = true;
            ctrlThreadStop = false;
            thread_t thr = nullptr;
            if (kernel_thread_start(ctrlCompleterEntry, this, &thr) == KERN_SUCCESS) {
                thread_deallocate(thr);
            } else {
                ctrlThreadRunning = false;
            }
        }
        if (!portsCreatedFlag) {
            if (this->HC_CREATE_PORTS() != kIOReturnSuccess) return false;
        }
        return true;
    }

    void free() override {
        if (qLock) {
            IOLockLock(qLock);
            streamerStop = true;
            ctrlThreadStop = true;
            IOLockWakeup(qLock, &ctrlDoneCnt, false);
            IOLockWakeup(qLock, &qCount, false);
            IOLockUnlock(qLock);
        }
        if (yuy2Buf) { IOFreeData(yuy2Buf, kMaxFrameBytes); yuy2Buf = nullptr; }
        if (qLock) { IOLockFree(qLock); qLock = nullptr; }
        super::free();
    }

    static IOReturn completeReqAction(OSObject *, void *arg0, void *, void *, void *) {
        if (arg0) uvc_req_complete(arg0);
        return kIOReturnSuccess;
    }

    void completeReqOnWorkLoop(void *req) {
        if (!req) return;
        IOService *dev = uvc_req_get_device(req);
        IOWorkLoop *wl = dev ? dev->getWorkLoop() : this->getWorkLoop();
        if (wl) (void)wl->runAction(completeReqAction, this, req);
        else uvc_req_complete(req);
    }

    void enqueueCtrlDoneLocked(void *req) {
        if (ctrlDoneCnt < kMaxQueue) {
            ctrlDoneQ[ctrlDoneCnt++] = req;
            IOLockWakeup(qLock, &ctrlDoneCnt, true);
        }
    }

    static void ctrlCompleterEntry(void *arg, wait_result_t) {
        static_cast<FuxiVirtualUvcController *>(arg)->ctrlCompleterLoop();
        thread_terminate(current_thread());
    }

    void ctrlCompleterLoop() {
        for (;;) {
            void *req = nullptr;
            IOLockLock(qLock);
            while (ctrlDoneCnt == 0 && !ctrlThreadStop) {
                AbsoluteTime dl{};
                clock_interval_to_deadline(kWakePollMs, kMillisecondScale, &dl);
                (void)IOLockSleepDeadline(qLock, &ctrlDoneCnt, dl, THREAD_UNINT);
            }
            if (ctrlThreadStop && ctrlDoneCnt == 0) {
                ctrlThreadRunning = false;
                IOLockUnlock(qLock);
                break;
            }
            req = ctrlDoneQ[0];
            for (size_t i = 1; i < ctrlDoneCnt; ++i) ctrlDoneQ[i - 1] = ctrlDoneQ[i];
            --ctrlDoneCnt;
            IOLockUnlock(qLock);

            completeReqOnWorkLoop(req);
            gUvcStats.ctrlDone++;
        }
    }

    IOReturn HC_CREATE_PORTS() override {
        if (portsCreatedFlag) return kIOReturnSuccess;
        portsCreatedFlag = true;
        IOReturn rc = super::HC_CREATE_PORTS();
        if (rc != kIOReturnSuccess) return rc;

        uint32_t camsToExpose[kCamCount]{};
        uint32_t nCams = 0;
        if (camIsProbed(kCamFront)) camsToExpose[nCams++] = kCamFront;
        if (camIsProbed(kCamRear))  camsToExpose[nCams++] = kCamRear;
        if (maxPortsConfig >= 4u) {
            if (camIsProbed(kCamRearUltra)) camsToExpose[nCams++] = kCamRearUltra;
            if (camIsProbed(kCamRearTele))  camsToExpose[nCams++] = kCamRearTele;
        }
        if (nCams > numPorts) nCams = numPorts;

        for (uint32_t i = 0; i < nCams; ++i) {
            const uint32_t portNum = i + 1u;
            const uint32_t camIdx = camsToExpose[i];
            portCamMap[portNum] = camIdx;

            OSDictionary *pdict = OSDictionary::withCapacity(6);
            if (!pdict) continue;
            OSData *pnData = OSData::withBytes(&portNum, sizeof(portNum));
            OSData *pData  = OSData::withBytes(&portNum, sizeof(portNum));
            OSNumber *conn = OSNumber::withNumber(255ULL, 32);
            const uint32_t locId = 0x05100000u + (portNum << 16);
            OSNumber *loc  = OSNumber::withNumber(locId, 32);
            if (pnData) { pdict->setObject("usb-port-number", pnData); pnData->release(); }
            if (pData)  { pdict->setObject("port", pData); pData->release(); }
            if (conn)   { pdict->setObject("UsbConnector", conn); conn->release(); }
            if (loc)    { pdict->setObject("locationID", loc); loc->release(); }

            auto *port = new FuxiVirtualUvcPort;
            if (port && port->init(pdict)) {
                port->camIdx = camIdx;
                port->powered = true;
                if (port->attach(this)) {
                    if (port->start(this)) {
                        ports[i] = port;
                        // Call IOService::registerService directly to bypass AppleUSBHostPort's
                        // IOUSBHostFamily __DATA_CONST lookup that faults on unfixed 0x0010... pointer.
                        port->IOService::registerService(0);
                        gUvcStats.portsCreated++;
                    } else {
                        port->detach(this);
                        port->release();
                    }
                } else {
                    port->release();
                }
            } else if (port) {
                port->release();
            }
            pdict->release();
        }
        publishUvcStats();
        return kIOReturnSuccess;
    }

    IOService *HC_CREATE_DEVICE(uint32_t speed, uint32_t routeOrPort, uint32_t options) override {
        uint16_t addr = ++nextUsbAddr;
        if (addr == 0 || addr > 127u) addr = nextUsbAddr = 1u;
        IOService *dev = this->HC_CREATE_IOUSB_DEVICE(speed ? speed : kUsbSpeedHigh, addr, options);
        if (dev) {
            uint32_t portNum = routeOrPort;
            if (portNum > kCamCount) portNum = (routeOrPort >> 20) & 0xfu;
            const uint32_t camIdx = (portNum >= 1u && portNum <= kCamCount) ? portCamMap[portNum] : portCamMap[1];
            if (camIdx < kCamCount) devByCam[camIdx] = dev;
            gUvcStats.devicesCreated++;
            publishUvcStats();
        }
        return dev;
    }

    IOReturn HC_DESTROY_DEVICE(IOService *dev) override {
        for (uint32_t i = 0; i < kCamCount; ++i) {
            if (devByCam[i] == dev) {
                devByCam[i] = nullptr;
                qcom_camera_stop(streamIdxForCam(i));
            }
        }
        return kIOReturnSuccess;
    }

    IOReturn HC_CREATE_PIPE_GATED(void *argsRaw, void **outPipe) override {
        if (!argsRaw || !outPipe) return kIOReturnBadArgument;
        const auto *a = static_cast<const CreatePipeArgs *>(argsRaw);
        const uint16_t addr = a->device ? uvc_dev_get_address(a->device) : 0u;
        void *pipe = uvc_pipe_create(a->endpointDescriptor, a->configurationDescriptor,
                                     this, a->device, a->interface, static_cast<uint8_t>(kUsbSpeedHigh), addr);
        *outPipe = pipe;
        if (!pipe) return kIOReturnNoMemory;
        gUvcStats.pipesCreated++;
        publishUvcStats();
        return kIOReturnSuccess;
    }

    uint32_t camForDevice(IOService *dev) const {
        if (dev) {
            for (uint32_t i = 0; i < kCamCount; ++i) {
                if (ports[i] && (ports[i]->createdDev == dev || dev->getProvider() == ports[i]))
                    return ports[i]->camIdx;
            }
            for (uint32_t i = 0; i < kCamCount; ++i)
                if (devByCam[i] == dev) return i;
            const uint16_t addr = uvc_dev_get_address(dev);
            if (addr >= 1 && addr <= kCamCount) return portCamMap[addr];
        }
        return portCamMap[1];
    }

    IOReturn handleVcControl(uint32_t camIdx, uint8_t entity, uint8_t cs, uint8_t bReq,
                             bool isIn, IOMemoryDescriptor *buf, uint32_t ioLen,
                             uint8_t *resp, uint32_t &respLen) {
        UvcControlState &csSt = ctrlState[camIdx];
        const uint32_t sIdx = streamIdxForCam(camIdx);
        uint8_t inData[8]{};
        if (!isIn && buf && ioLen > 0u) {
            const uint32_t n = ioLen < sizeof(inData) ? ioLen : static_cast<uint32_t>(sizeof(inData));
            buf->readBytes(0, inData, n);
        }

        if (entity == fuxi_uvc::kEntityCameraTerminal) {
            switch (cs) {
            case fuxi_uvc::kCtAeModeControl: { // 1 byte bitmask: 0x01 Manual, 0x08 Aperture Priority
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    const uint8_t v = inData[0];
                    const bool isAuto = (v == 0x02u || v == 0x08u);
                    csSt.aeMode = isAuto ? 0x08u : 0x01u;
                    (void)qcom_camera_set_ae_auto(sIdx, isAuto ? 1 : 0);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)      { resp[0] = csSt.aeMode; respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)      { resp[0] = 0x09u;       respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)      { resp[0] = 0x08u;       respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo)     { resp[0] = 0x03u;       respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)      { putLe16(resp, 1u);     respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            case fuxi_uvc::kCtExposureTimeAbs: { // 4 bytes, 100 us units [1..333]
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    uint32_t v = (ioLen >= 4u) ? getLe32(inData) : 100u;
                    if (v < 1u) v = 1u;
                    if (v > 333u) v = 333u;
                    csSt.expTime100Us = v;
                    csSt.aeMode = 0x01u;
                    (void)qcom_camera_set_ae_auto(sIdx, 0);
                    const QcomCamSensorId sid = sensorIdForCam(camIdx, desiredRearSensor);
                    const uint32_t lines = exp100UsToLines(sid, modeForCommit(commitState[camIdx]), v);
                    (void)qcom_camera_set_exposure(sIdx, lines);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)      { putLe32(resp, csSt.expTime100Us); respLen = 4u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMin)      { putLe32(resp, 1u);                respLen = 4u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)      { putLe32(resp, 333u);              respLen = 4u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)      { putLe32(resp, 1u);                respLen = 4u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)      { putLe32(resp, 100u);              respLen = 4u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo)     { resp[0] = 0x03u;                  respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)      { putLe16(resp, 4u);                respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            case fuxi_uvc::kCtFocusAbs: { // 2 bytes, AK7314 DAC [0..1023]
                if (!fuxi_uvc::camSupportsFocus(camIdx)) return kIOReturnUnsupported;
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    uint16_t dac = (ioLen >= 2u) ? getLe16(inData) : 300u;
                    if (dac > 1023u) dac = 1023u;
                    csSt.focusAbs = dac;
                    csSt.focusAuto = 0u;
                    (void)qcom_camera_set_focus_auto(sIdx, 0);
                    (void)qcom_camera_set_focus_dac(sIdx, dac);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur) {
                        const uint16_t live = qcom_camera_get_focus_dac(sIdx);
                        putLe16(resp, live ? live : csSt.focusAbs);
                        respLen = 2u;
                        return kIOReturnSuccess;
                    }
                    if (bReq == fuxi_uvc::kUvcGetMin)      { putLe16(resp, 0u);    respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)      { putLe16(resp, 1023u); respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)      { putLe16(resp, 1u);    respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)      { putLe16(resp, 300u);  respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo)     { resp[0] = 0x03u;      respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)      { putLe16(resp, 2u);    respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            case fuxi_uvc::kCtFocusAuto: { // 1 byte boolean
                if (!fuxi_uvc::camSupportsFocus(camIdx)) return kIOReturnUnsupported;
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    const uint8_t on = inData[0] ? 1u : 0u;
                    csSt.focusAuto = on;
                    (void)qcom_camera_set_focus_auto(sIdx, on);
                    if (on) (void)qcom_camera_trigger_af(sIdx);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)      { resp[0] = csSt.focusAuto; respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMin)      { resp[0] = 0u;             respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)      { resp[0] = 1u;             respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)      { resp[0] = 1u;             respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)      { resp[0] = 1u;             respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo)     { resp[0] = 0x03u;          respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)      { putLe16(resp, 1u);        respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            case fuxi_uvc::kCtZoomAbs: { // 2 bytes [60..320] optical rear lens switch (0.6x/1.0x/3.2x)
                if (!fuxi_uvc::camSupportsOpticalZoom(camIdx)) return kIOReturnUnsupported;
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    uint16_t z = (ioLen >= 2u) ? getLe16(inData) : fuxi_uvc::kZoomDefault;
                    if (z < fuxi_uvc::kZoomMin) z = fuxi_uvc::kZoomMin;
                    if (z > fuxi_uvc::kZoomMax) z = fuxi_uvc::kZoomMax;
                    csSt.zoomAbs = z;
                    const uint32_t targetCam = fuxi_uvc::rearSensorForZoom(z);
                    QcomCamSensorId nextSensor = QCOM_CAM_REAR_MAIN;
                    if (targetCam == kCamRearUltra && camIsProbed(kCamRearUltra)) nextSensor = QCOM_CAM_REAR_ULTRA;
                    else if (targetCam == kCamRearTele && camIsProbed(kCamRearTele)) nextSensor = QCOM_CAM_REAR_TELE;
                    __atomic_store_n(&desiredRearSensor, nextSensor, __ATOMIC_RELEASE);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)  { putLe16(resp, csSt.zoomAbs);           respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMin)  { putLe16(resp, fuxi_uvc::kZoomMin);     respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)  { putLe16(resp, fuxi_uvc::kZoomMax);     respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)  { putLe16(resp, 1u);                     respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)  { putLe16(resp, fuxi_uvc::kZoomDefault); respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo) { resp[0] = 0x03u;                       respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)  { putLe16(resp, 2u);                     respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            default:
                break;
            }
        } else if (entity == fuxi_uvc::kEntityProcessingUnit) {
            switch (cs) {
            case fuxi_uvc::kPuBrightness: { // 2 bytes signed [-64..+64]
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    int16_t v = (ioLen >= 2u) ? static_cast<int16_t>(getLe16(inData)) : 0;
                    if (v < -64) v = -64;
                    if (v > 64)  v = 64;
                    csSt.brightness = v;
                    (void)qcom_camera_set_brightness(sIdx, v);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)  { putLe16(resp, static_cast<uint16_t>(csSt.brightness)); respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMin)  { putLe16(resp, static_cast<uint16_t>(static_cast<int16_t>(-64))); respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)  { putLe16(resp, 64u);   respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)  { putLe16(resp, 1u);    respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)  { putLe16(resp, 0u);    respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo) { resp[0] = 0x03u;      respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)  { putLe16(resp, 2u);    respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            case fuxi_uvc::kPuGain: { // 2 bytes Q8 [256..4096]
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    uint16_t g = (ioLen >= 2u) ? getLe16(inData) : 1024u;
                    if (g < 256u) g = 256u;
                    if (g > 4096u) g = 4096u;
                    csSt.gainQ8 = g;
                    (void)qcom_camera_set_gain_q8(sIdx, g);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)  { putLe16(resp, csSt.gainQ8); respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMin)  { putLe16(resp, 256u);        respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)  { putLe16(resp, 4096u);       respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)  { putLe16(resp, 16u);         respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)  { putLe16(resp, 1024u);       respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo) { resp[0] = 0x03u;            respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)  { putLe16(resp, 2u);          respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            case fuxi_uvc::kPuPowerLineFreq: { // 1 byte: 0=Disabled, 1=50Hz, 2=60Hz
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    uint8_t m = inData[0];
                    if (m > 2u) m = 1u;
                    csSt.powerLineFreq = m;
                    (void)qcom_camera_set_antibanding(sIdx, static_cast<QcomCamAntibandingMode>(m));
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)  { resp[0] = csSt.powerLineFreq; respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMin)  { resp[0] = 0u;                 respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)  { resp[0] = 2u;                 respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)  { resp[0] = 1u;                 respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)  { resp[0] = 1u;                 respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo) { resp[0] = 0x03u;              respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)  { putLe16(resp, 1u);            respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            case fuxi_uvc::kPuWbTemp: { // 2 bytes [2000..8500] K
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    uint16_t k = (ioLen >= 2u) ? getLe16(inData) : 5000u;
                    if (k < 2000u) k = 2000u;
                    if (k > 8500u) k = 8500u;
                    csSt.wbTempK = k;
                    csSt.wbAuto = 0u;
                    (void)qcom_camera_set_wb_temp(sIdx, k);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)  { putLe16(resp, csSt.wbTempK); respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMin)  { putLe16(resp, 2000u);        respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)  { putLe16(resp, 8500u);        respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)  { putLe16(resp, 50u);          respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)  { putLe16(resp, 5000u);        respLen = 2u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo) { resp[0] = 0x03u;             respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)  { putLe16(resp, 2u);           respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            case fuxi_uvc::kPuWbTempAuto: { // 1 byte boolean
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    const uint8_t on = inData[0] ? 1u : 0u;
                    csSt.wbAuto = on;
                    (void)qcom_camera_set_wb_auto(sIdx, on);
                    respLen = ioLen;
                    return kIOReturnSuccess;
                }
                if (isIn) {
                    if (bReq == fuxi_uvc::kUvcGetCur)  { resp[0] = csSt.wbAuto; respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMin)  { resp[0] = 0u;          respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetMax)  { resp[0] = 1u;          respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetRes)  { resp[0] = 1u;          respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetDef)  { resp[0] = 1u;          respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetInfo) { resp[0] = 0x03u;       respLen = 1u; return kIOReturnSuccess; }
                    if (bReq == fuxi_uvc::kUvcGetLen)  { putLe16(resp, 1u);     respLen = 2u; return kIOReturnSuccess; }
                }
                return kIOReturnUnsupported;
            }
            default:
                break;
            }
        } else if (entity == 0u && cs == 0x02u && isIn && bReq == fuxi_uvc::kUvcGetCur) {
            // VC_REQUEST_ERROR_CODE_CONTROL
            resp[0] = 0u;
            respLen = 1u;
            return kIOReturnSuccess;
        }
        return kIOReturnUnsupported;
    }

    IOReturn handleControl(void *req, uint32_t camIdx, const UsbSetupPacket *s) {
        gUvcStats.ctrlReqs++;
        IOMemoryDescriptor *buf = uvc_req_get_buffer(req);
        const uint32_t ioLen = uvc_req_get_io_length(req);
        const bool isIn = (s->bmRequestType & 0x80u) != 0;
        const uint8_t reqType = (s->bmRequestType >> 5) & 0x03u;
        const uint8_t recip   = s->bmRequestType & 0x1fu;

        uint8_t resp[320]{};
        uint32_t respLen = 0;
        IOReturn status = kIOReturnSuccess;

        if (reqType == 0) {
            switch (s->bRequest) {
            case 0x06: {
                const uint8_t dType = static_cast<uint8_t>(s->wValue >> 8);
                const uint8_t dIdx  = static_cast<uint8_t>(s->wValue & 0xffu);
                if (dType == 0x01) {
                    respLen = fuxi_uvc::buildDeviceDesc(camIdx, resp);
                } else if (dType == 0x02) {
                    respLen = fuxi_uvc::buildConfigDesc(camIdx, resp, sizeof(resp));
                } else if (dType == 0x06) {
                    memcpy(resp, fuxi_uvc::kDeviceQualDesc, sizeof(fuxi_uvc::kDeviceQualDesc));
                    respLen = sizeof(fuxi_uvc::kDeviceQualDesc);
                } else if (dType == 0x03) {
                    respLen = fuxi_uvc::buildStringDesc(dIdx, camIdx, resp, sizeof(resp));
                    if (!respLen) status = kIOReturnNotResponding;
                } else {
                    status = kIOReturnUnsupported;
                }
                break;
            }
            case 0x05: break;
            case 0x09: cfgVal[camIdx] = static_cast<uint8_t>(s->wValue & 0xffu); break;
            case 0x08: resp[0] = cfgVal[camIdx]; respLen = 1; break;
            case 0x0B: break;
            case 0x0A: resp[0] = 0; respLen = 1; break;
            case 0x00: resp[0] = 0; resp[1] = 0; respLen = 2; break;
            case 0x01:
            case 0x03: break;
            default: status = kIOReturnUnsupported; break;
            }
        } else if (reqType == 1 && recip == 1) {
            const uint8_t iface  = static_cast<uint8_t>(s->wIndex & 0xffu);
            const uint8_t entity = static_cast<uint8_t>(s->wIndex >> 8);
            const uint8_t cs     = static_cast<uint8_t>(s->wValue >> 8);
            const uint8_t bReq   = s->bRequest;

            if (iface == 1 && (cs == fuxi_uvc::kVsProbeControl || cs == fuxi_uvc::kVsCommitControl)) {
                UvcProbeCommit &st = (cs == fuxi_uvc::kVsProbeControl) ? probeState[camIdx] : commitState[camIdx];
                if (cs == fuxi_uvc::kVsProbeControl) gUvcStats.uvcProbeReqs++;
                else                                 gUvcStats.uvcCommitReqs++;

                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    UvcProbeCommit incoming = st;
                    if (buf && ioLen >= 26u) {
                        const uint32_t n = ioLen < sizeof(UvcProbeCommit)
                                               ? ioLen : static_cast<uint32_t>(sizeof(UvcProbeCommit));
                        buf->readBytes(0, &incoming, n);
                    }
                    st = fuxi_uvc::negotiateProbeCommit(incoming);
                    if (cs == fuxi_uvc::kVsCommitControl) {
                        probeState[camIdx] = st;
                    }
                    respLen = ioLen;
                } else if (isIn && (bReq == fuxi_uvc::kUvcGetCur || bReq == fuxi_uvc::kUvcGetMin ||
                                    bReq == fuxi_uvc::kUvcGetMax || bReq == fuxi_uvc::kUvcGetDef)) {
                    UvcProbeCommit out = st;
                    if (bReq == fuxi_uvc::kUvcGetDef) {
                        out = fuxi_uvc::defaultProbeCommit();
                    } else if (bReq == fuxi_uvc::kUvcGetMin) {
                        out = fuxi_uvc::probeCommitFor(st.bFrameIndex, kInterval60Fps);
                    } else if (bReq == fuxi_uvc::kUvcGetMax) {
                        out = fuxi_uvc::probeCommitFor(st.bFrameIndex, fuxi_uvc::kInterval30Fps);
                    }
                    const uint32_t n = (ioLen >= 34u) ? 34u : ((ioLen >= 26u) ? 26u : ioLen);
                    memcpy(resp, &out, n);
                    respLen = n;
                } else if (isIn && bReq == fuxi_uvc::kUvcGetLen) {
                    putLe16(resp, 34u); respLen = 2u;
                } else if (isIn && bReq == fuxi_uvc::kUvcGetInfo) {
                    resp[0] = 0x03u; respLen = 1u;
                } else {
                    status = kIOReturnUnsupported;
                }
            } else if (iface == 1 && (cs == fuxi_uvc::kVsStillProbeControl || cs == fuxi_uvc::kVsStillCommitControl)) {
                UvcStillProbeCommit &st = (cs == fuxi_uvc::kVsStillProbeControl)
                                              ? stillProbeState[camIdx] : stillCommitState[camIdx];
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    UvcStillProbeCommit incoming = st;
                    if (buf && ioLen >= sizeof(UvcStillProbeCommit)) {
                        buf->readBytes(0, &incoming, sizeof(UvcStillProbeCommit));
                    }
                    st = fuxi_uvc::stillProbeCommitFor(incoming.bFrameIndex);
                    if (cs == fuxi_uvc::kVsStillCommitControl) stillProbeState[camIdx] = st;
                    respLen = ioLen;
                } else if (isIn && (bReq == fuxi_uvc::kUvcGetCur || bReq == fuxi_uvc::kUvcGetMin ||
                                    bReq == fuxi_uvc::kUvcGetMax || bReq == fuxi_uvc::kUvcGetDef)) {
                    UvcStillProbeCommit out = (bReq == fuxi_uvc::kUvcGetCur)
                                                  ? st : fuxi_uvc::defaultStillProbeCommit();
                    const uint32_t n = ioLen < sizeof(out) ? ioLen : static_cast<uint32_t>(sizeof(out));
                    memcpy(resp, &out, n);
                    respLen = n;
                } else if (isIn && bReq == fuxi_uvc::kUvcGetLen) {
                    putLe16(resp, static_cast<uint16_t>(sizeof(UvcStillProbeCommit))); respLen = 2u;
                } else if (isIn && bReq == fuxi_uvc::kUvcGetInfo) {
                    resp[0] = 0x03u; respLen = 1u;
                } else {
                    status = kIOReturnUnsupported;
                }
            } else if (iface == 1 && cs == fuxi_uvc::kVsStillImageTrigger) {
                if (bReq == fuxi_uvc::kUvcSetCur && !isIn) {
                    uint8_t trig = 0;
                    if (buf && ioLen >= 1u) buf->readBytes(0, &trig, 1u);
                    if (trig == 1u) {
                        __atomic_store_n(&pendingStill[camIdx], true, __ATOMIC_RELEASE);
                        gUvcStats.stillTriggers++;
                    }
                    respLen = ioLen;
                } else if (isIn && bReq == fuxi_uvc::kUvcGetCur) {
                    resp[0] = __atomic_load_n(&pendingStill[camIdx], __ATOMIC_ACQUIRE) ? 1u : 0u;
                    respLen = 1u;
                } else if (isIn && bReq == fuxi_uvc::kUvcGetInfo) {
                    resp[0] = 0x03u; respLen = 1u;
                } else {
                    status = kIOReturnUnsupported;
                }
            } else if (iface == 0) {
                status = handleVcControl(camIdx, entity, cs, bReq, isIn, buf, ioLen, resp, respLen);
            } else {
                status = kIOReturnUnsupported;
            }
        } else {
            status = kIOReturnUnsupported;
        }

        uint32_t xfer = 0;
        if (status == kIOReturnSuccess) {
            if (isIn) {
                xfer = respLen < ioLen ? respLen : ioLen;
                if (buf && xfer > 0) buf->writeBytes(0, resp, xfer);
            } else {
                xfer = ioLen;
            }
        }

        uvc_req_set_status(req, status);
        uvc_req_set_bytes_transferred(req, xfer);
        uvc_req_set_timestamp(req, mach_absolute_time());
        publishUvcStats();

        IOLockLock(qLock);
        if (ctrlDoneCnt < kMaxQueue) {
            enqueueCtrlDoneLocked(req);
            IOLockUnlock(qLock);
        } else {
            IOLockUnlock(qLock);
            uvc_req_complete(req);
            gUvcStats.ctrlDone++;
        }
        return kIOReturnSuccess;
    }

    IOReturn HC_IO_GATED(void *req) override {
        if (!req) return kIOReturnBadArgument;
        IOService *dev = uvc_req_get_device(req);
        const uint32_t camIdx = camForDevice(dev);
        void *pipe = uvc_req_get_pipe(req);
        const auto *ep = pipe ? static_cast<const uint8_t *>(uvc_pipe_get_ep_desc(pipe, 0)) : nullptr;
        const uint8_t epAddr = ep ? ep[2] : 0u;
        const uint8_t epAttr = ep ? (ep[3] & 0x03u) : 0u;

        if (!ep || (epAddr & 0x0fu) == 0u || epAttr == 0u) {
            const auto *setup = static_cast<const UsbSetupPacket *>(uvc_req_get_setup(req));
            if (setup) return handleControl(req, camIdx, setup);
        }

        const bool isBulk = (epAddr == 0x81u);

        IOLockLock(qLock);
        if (qCount >= kMaxQueue) {
            IOLockUnlock(qLock);
            uvc_req_set_status(req, kIOReturnNoResources);
            uvc_req_set_bytes_transferred(req, 0);
            uvc_req_complete(req);
            return kIOReturnSuccess;
        }
        queue[qCount++] = QueuedReq{req, pipe, camIdx, isBulk};
        if (isBulk) {
            gUvcStats.bulkReqs++;
            IOLockWakeup(qLock, &qCount, true);
        }
        bool needStartThread = isBulk && !streamerRunning;
        if (needStartThread) {
            streamerRunning = true;
            streamerStop = false;
        }
        IOLockUnlock(qLock);

        if (needStartThread) {
            thread_t thr = nullptr;
            if (kernel_thread_start(bulkStreamerEntry, this, &thr) == KERN_SUCCESS) {
                thread_deallocate(thr);
            } else {
                IOLockLock(qLock);
                streamerRunning = false;
                IOLockUnlock(qLock);
            }
        }
        return kIOReturnSuccess;
    }

    void abortPipeReqs(void *pipe, IOReturn status) {
        void *toAbort[kMaxQueue];
        size_t nAbort = 0;

        IOLockLock(qLock);
        size_t dst = 0;
        for (size_t i = 0; i < qCount; ++i) {
            if (!pipe || queue[i].pipe == pipe) toAbort[nAbort++] = queue[i].req;
            else queue[dst++] = queue[i];
        }
        qCount = dst;
        IOLockUnlock(qLock);

        for (size_t i = 0; i < nAbort; ++i) {
            gUvcStats.bulkAborts++;
            uvc_req_set_status(toAbort[i], status);
            uvc_req_set_bytes_transferred(toAbort[i], 0);
            IOService *dev = uvc_req_get_device(toAbort[i]);
            IOWorkLoop *wl = dev ? dev->getWorkLoop() : nullptr;
            if (wl && !wl->inGate()) {
                IOLockLock(qLock);
                if (ctrlDoneCnt < kMaxQueue) {
                    enqueueCtrlDoneLocked(toAbort[i]);
                    IOLockUnlock(qLock);
                    continue;
                }
                IOLockUnlock(qLock);
            }
            uvc_req_complete(toAbort[i]);
        }
    }

    IOReturn HC_ABORT_PIPE_GATED(void *pipe, IOReturn status, IOService *) override {
        abortPipeReqs(pipe, status ? status : kIOReturnAborted);
        return kIOReturnSuccess;
    }
    IOReturn HC_CLEAR_PIPE_STALL_GATED(void *) override { return kIOReturnSuccess; }
    IOReturn HC_SUSPEND_PIPES_GATED(void *) override { return kIOReturnSuccess; }
    IOReturn HC_RESUME_PIPES_GATED(void *) override { return kIOReturnSuccess; }
    IOReturn HC_ADJUST_PIPE_GATED(void *, void *) override { return kIOReturnSuccess; }
    IOReturn HC_CLOSE_PIPE_GATED(void *pipe) override { abortPipeReqs(pipe, kIOReturnAborted); return kIOReturnSuccess; }
    IOReturn HC_ENABLE_STREAMS_GATED(void *) override { return kIOReturnUnsupported; }
    IOReturn HC_DISABLE_STREAMS_GATED(void *) override { return kIOReturnUnsupported; }
    IOReturn HC_CREATE_STREAM_GATED(void *, void *, uint32_t, void **) override { return kIOReturnUnsupported; }
    IOReturn HC_ABORT_STREAM_GATED(void *, IOReturn) override { return kIOReturnUnsupported; }
    IOReturn HC_CLOSE_STREAM_GATED(void *) override { return kIOReturnUnsupported; }
    void *HC_GET_DMA_COMMAND(uint32_t, uint32_t) override { return nullptr; }
    bool HC_FILTER_OCCURRED(void *) override { return false; }
    void HC_INTERRUPT_OCCURRED(void *, int) override {}
    uint64_t HC_GET_RAW_MICROFRAME() override { return nowMicroframes(); }
    uint64_t HC_MAKE_MICROFRAME(uint64_t frame, uint64_t) const override { return frame; }
    IOReturn HC_GEN_REF_MICROFRAME(uint64_t &out) override { out = nowMicroframes(); return kIOReturnSuccess; }

    bool waitPopBulkReq(QueuedReq &out) {
        IOLockLock(qLock);
        for (;;) {
            for (size_t i = 0; i < qCount; ++i) {
                if (queue[i].isBulk) {
                    out = queue[i];
                    for (size_t j = i + 1; j < qCount; ++j) queue[j - 1] = queue[j];
                    --qCount;
                    IOLockUnlock(qLock);
                    return true;
                }
            }
            if (streamerStop) { IOLockUnlock(qLock); return false; }
            AbsoluteTime dl{};
            clock_interval_to_deadline(kIdleCloseMs, kMillisecondScale, &dl);
            const int wr = IOLockSleepDeadline(qLock, &qCount, dl, THREAD_UNINT);
            if (wr == THREAD_TIMED_OUT) {
                bool hasBulk = false;
                for (size_t i = 0; i < qCount; ++i) if (queue[i].isBulk) { hasBulk = true; break; }
                if (!hasBulk) { IOLockUnlock(qLock); return false; }
            }
        }
    }

    static void bulkStreamerEntry(void *arg, wait_result_t) {
        static_cast<FuxiVirtualUvcController *>(arg)->bulkStreamerLoop();
        thread_terminate(current_thread());
    }

    void bulkStreamerLoop() {
        if (!yuy2Buf) yuy2Buf = static_cast<uint8_t *>(IOMallocData(kMaxFrameBytes));
        if (!yuy2Buf) {
            IOLockLock(qLock); streamerRunning = false; IOLockUnlock(qLock);
            return;
        }

        uint32_t openCam = UINT32_MAX, failedCam = UINT32_MAX;
        uint32_t openStream = UINT32_MAX;
        QcomCamSensorId openSensor = QCOM_CAM_SENSOR_COUNT;
        QcomCamModeId openMode = QCOM_CAM_MODE_COUNT;
        uint64_t lastRetryNs = 0;
        uint32_t curW = fuxi_uvc::kFrameWidth;
        uint32_t curH = fuxi_uvc::kFrameHeight;
        uint32_t curFrameBytes = fuxi_uvc::kFrameBytes;
        uint32_t frameOff = curFrameBytes, lastSeq = 0, framePts = 0;
        bool curFrameIsStill = false;
        uint8_t fid = 0;

        while (!streamerStop) {
            QueuedReq qr{};
            if (!waitPopBulkReq(qr)) break;

            const UvcProbeCommit cfg = commitState[qr.camIdx];
            const FrameSpec &fs = fuxi_uvc::frameSpecForIndex(cfg.bFrameIndex);
            const QcomCamModeId wantMode = modeForCommit(cfg);
            const QcomCamSensorId wantRear = __atomic_load_n(&desiredRearSensor, __ATOMIC_ACQUIRE);
            const QcomCamSensorId wantSensor = sensorIdForCam(qr.camIdx, wantRear);
            const uint32_t wantStream = streamIdxForCam(qr.camIdx);
            const bool is60Fps = (cfg.dwFrameInterval <= 200000u);

            const bool needReopen = (openCam != qr.camIdx) || (openSensor != wantSensor) || (openMode != wantMode);
            if (needReopen) {
                const uint64_t nowNs = nowNanoseconds();
                if (failedCam != qr.camIdx || openSensor != wantSensor || openMode != wantMode ||
                    (nowNs - lastRetryNs) >= kRetryBackoffNs) {
                    if (openStream < 2u) { qcom_camera_stop(openStream); gUvcStats.streamCloses++; }
                    if (wantStream == 0u) (void)qcom_camera_select_rear(wantSensor);
                    (void)qcom_camera_set_mode(wantStream, wantMode);
                    if (qcom_camera_start(wantStream) == 0) {
                        openCam = qr.camIdx;
                        openStream = wantStream;
                        openSensor = wantSensor;
                        openMode = wantMode;
                        failedCam = UINT32_MAX;
                        gUvcStats.streamOpens++;
                    } else {
                        openCam = UINT32_MAX;
                        openStream = UINT32_MAX;
                        openSensor = QCOM_CAM_SENSOR_COUNT;
                        openMode = QCOM_CAM_MODE_COUNT;
                        failedCam = qr.camIdx;
                        lastRetryNs = nowNs;
                    }
                    curW = fs.width;
                    curH = fs.height;
                    curFrameBytes = fs.frameBytes;
                    frameOff = curFrameBytes;
                    lastSeq = 0;
                    curFrameIsStill = false;
                }
            }

            if (frameOff >= curFrameBytes) {
                bool gotReal = false;
                const bool wantStill = __atomic_exchange_n(&pendingStill[qr.camIdx], false, __ATOMIC_ACQ_REL);
                if (wantStill) {
                    const FrameSpec &ss = fuxi_uvc::stillSpecForIndex(stillCommitState[qr.camIdx].bFrameIndex);
                    curW = ss.width;
                    curH = ss.height;
                    curFrameBytes = ss.frameBytes;
                    curFrameIsStill = true;
                    if (openStream < 2u) {
                        gotReal = (qcom_camera_capture_still_yuy2(openStream, yuy2Buf, curW, curH,
                                                                  0, kFrameWait30Ms * 2u) >= 0);
                    }
                } else {
                    curW = fs.width;
                    curH = fs.height;
                    curFrameBytes = fs.frameBytes;
                    curFrameIsStill = false;
                    if (openStream < 2u) {
                        const uint32_t waitMs = is60Fps ? kFrameWait60Ms : kFrameWait30Ms;
                        gotReal = (qcom_camera_grab_yuy2(openStream, yuy2Buf, curW, curH,
                                                         &lastSeq, waitMs) >= 0);
                    }
                }
                if (!gotReal) {
                    fillNeutralBlackYuy2(yuy2Buf, curFrameBytes);
                    IOSleep(is60Fps ? 16u : 33u);
                }
                frameOff = 0;
                fid ^= 1u;
                framePts = static_cast<uint32_t>((nowNanoseconds() / 1000ULL) * 48ULL);
            }

            IOMemoryDescriptor *buf = uvc_req_get_buffer(qr.req);
            const uint32_t reqLen = uvc_req_get_io_length(qr.req);
            bool isEof = false;
            const uint32_t payload = fuxi_uvc::computeChunkSize(frameOff, curFrameBytes, reqLen, &isEof);

            uint8_t hdr[12]{};
            const uint16_t sof = static_cast<uint16_t>((nowMicroframes() >> 3) & 0x7ffu);
            fuxi_uvc::buildPayloadHeader(hdr, fid, isEof, framePts, sof, curFrameIsStill);

            uint32_t xfer = 0;
            if (buf && reqLen >= kHeaderBytes) {
                buf->writeBytes(0, hdr, kHeaderBytes);
                if (payload > 0) buf->writeBytes(kHeaderBytes, yuy2Buf + frameOff, payload);
                xfer = kHeaderBytes + payload;
            }
            frameOff += payload;
            if (isEof) {
                gUvcStats.bulkFramesSent++;
                publishUvcStats();
            }

            uvc_req_set_status(qr.req, kIOReturnSuccess);
            uvc_req_set_bytes_transferred(qr.req, xfer);
            uvc_req_set_timestamp(qr.req, mach_absolute_time());
            completeReqOnWorkLoop(qr.req);
        }

        if (openStream < 2u) {
            qcom_camera_stop(openStream);
            gUvcStats.streamCloses++;
        }

        IOLockLock(qLock);
        streamerRunning = false;
        IOLockUnlock(qLock);
    }
};

OSDefineMetaClassAndStructors(FuxiVirtualUvcController, AppleUSBHostController)

extern "C" void fuxi_virtual_uvc_static_init(void) __asm__("__GLOBAL__sub_I_FuxiVirtualUvc.cpp");

static FuxiVirtualUvcController *gUvcController;

extern "C" void fuxi_uvc_start(void)
{
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gUvcStarted, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;

    gUvcStats.stage = 1;
    uint32_t maxPortsCfg = 2u;
    (void)PE_parse_boot_argn("cam-uvc-ports", &maxPortsCfg, sizeof(maxPortsCfg));
    if (maxPortsCfg != 4u) maxPortsCfg = 2u;

    uint32_t portCount = 0;
    if (camIsProbed(kCamFront)) portCount++;
    if (camIsProbed(kCamRear))  portCount++;
    if (maxPortsCfg >= 4u) {
        if (camIsProbed(kCamRearUltra)) portCount++;
        if (camIsProbed(kCamRearTele))  portCount++;
    }
    if (portCount == 0) {
        gUvcStats.stage = 2;
        publishUvcStats();
        return;
    }

    (void)OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBCommon");
    (void)OSKextLoadKextWithIdentifier("com.apple.iokit.IOUSBHostFamily");
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) { gUvcStats.stage = 91; publishUvcStats(); return; }
    fuxi_virtual_uvc_static_init();
    if (OSMetaClass::postModLoad(handle)) { gUvcStats.stage = 92; publishUvcStats(); return; }

    IOService *platform = IOService::getPlatform();
    if (!platform) { gUvcStats.stage = 3; publishUvcStats(); return; }

    IOService *nub = new IOService;
    if (!nub || !nub->init()) { OSSafeReleaseNULL(nub); gUvcStats.stage = 4; publishUvcStats(); return; }
    nub->setName("fuxi-virtual-uvc");
    if (!nub->attach(platform) || !nub->start(platform)) {
        nub->detach(platform); nub->release();
        gUvcStats.stage = 5;
        publishUvcStats();
        return;
    }
    static IOPMPowerState kNubStates[2] = {
        {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, kIOPMDeviceUsable, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    };
    nub->PMinit();
    platform->joinPMtree(nub);
    if (nub->registerPowerDriver(nub, kNubStates, 2) == kIOReturnSuccess) {
        nub->makeUsable();
        nub->changePowerStateTo(1);
        nub->changePowerStateToPriv(1);
    }

    auto *hc = new FuxiVirtualUvcController;
    if (!hc) { gUvcStats.stage = 6; publishUvcStats(); return; }

    OSDictionary *props = OSDictionary::withCapacity(6);
    if (props) {
        OSData *pc = OSData::withBytes(&portCount, sizeof(portCount));
        OSNumber *loc = OSNumber::withNumber(0x05000000ULL, 32);
        if (pc)  { props->setObject("port-count", pc); pc->release(); }
        if (loc) { props->setObject("locationID", loc); loc->release(); }
    }
    if (!hc->init(props)) { OSSafeReleaseNULL(props); hc->release(); gUvcStats.stage = 7; publishUvcStats(); return; }
    OSSafeReleaseNULL(props);
    hc->numPorts = portCount;
    hc->maxPortsConfig = maxPortsCfg;
    hc->setName("FuxiVirtualUvcController");

    if (!hc->attach(nub)) { hc->release(); gUvcStats.stage = 8; publishUvcStats(); return; }
    if (!hc->start(nub)) { hc->detach(nub); hc->release(); gUvcStats.stage = 9; publishUvcStats(); return; }
    hc->registerService();
    gUvcController = hc;
    gUvcStats.stage = 10;
    publishUvcStats();

    for (unsigned w = 0; w < 20 && hc->getPowerState() < 3; ++w) IOSleep(10);
    if (hc->getPowerState() < 3) {
        (void)hc->powerStateWillChangeTo(kIOPMPowerOn, 3, hc);
        gUvcStats.hcPwrRc = hc->setPowerState(3, hc);
        if (gUvcStats.hcPwrRc != kIOReturnSuccess && !nub->isOpen(hc)) {
            nub->open(hc);
            gUvcStats.hcPwrRc = hc->setPowerState(3, hc);
        }
        (void)hc->powerStateDidChangeTo(kIOPMPowerOn, 3, hc);
    } else {
        gUvcStats.hcPwrRc = kIOReturnSuccess;
    }
    IOSleep(40);

    for (uint32_t i = 0; i < kCamCount; ++i) {
        FuxiVirtualUvcPort *p = hc->ports[i];
        if (!p) continue;
        IOReturn prc = kIOReturnSuccess;
        if (p->getPowerState() < 3) {
            (void)p->powerStateWillChangeTo(kIOPMPowerOn, 3, p);
            prc = p->setPowerState(3, p);
            (void)p->powerStateDidChangeTo(kIOPMPowerOn, 3, p);
        }
        if (i == 0) gUvcStats.p0PwrRc = prc;
        IOReturn rrc = uvc_port_reset(p, 0, 0);
        for (int wait = 0; wait < 25 && !p->createdDev && !hc->devByCam[p->camIdx]; ++wait) {
            if (wait == 10) {
                if (p->getPowerState() < 3) {
                    (void)p->powerStateWillChangeTo(kIOPMPowerOn, 3, p);
                    (void)p->setPowerState(3, p);
                    (void)p->powerStateDidChangeTo(kIOPMPowerOn, 3, p);
                }
                rrc = uvc_port_reset(p, 0, 0);
            }
            IOSleep(20);
        }
        if (i == 0) gUvcStats.p0ResetRc = rrc;
        else if (i == 1) gUvcStats.p1ResetRc = rrc;

        IOService *dev = p->createdDev ? p->createdDev : hc->devByCam[p->camIdx];
        if (!dev) continue;
        hc->devByCam[p->camIdx] = dev;
        IOReturn drc = kIOReturnSuccess;
        if (dev->getPowerState() < 2) {
            (void)dev->powerStateDidChangeTo(kIOPMPowerOn, 3, p);
            drc = dev->setPowerState(2, dev);
        }
        if (i == 0) gUvcStats.d0PwrRc = drc;
        else if (i == 1) gUvcStats.d1PwrRc = drc;
        IOSleep(80);
    }
    gUvcStats.stage = 11;
    publishUvcStats();
    IOLog("[fuxi-uvc] started stage=%u ports=%u devs=%u (mode=%u-port)\n",
          gUvcStats.stage, gUvcStats.portsCreated, gUvcStats.devicesCreated, maxPortsCfg);
}

extern "C" size_t fuxi_uvc_report(char *dst, size_t cap)
{
    if (!dst || !cap) return 0;
    const unsigned long hcPwr = gUvcController ? gUvcController->getPowerState() : 99ul;
    const unsigned long p0Pwr = (gUvcController && gUvcController->ports[0]) ? gUvcController->ports[0]->getPowerState() : 99ul;
    const int n = snprintf(dst, cap,
        "uvc: stage=%u pwr=%lu/%lu prc=0x%x/0x%x rrc=0x%x/0x%x drc=0x%x/0x%x ports=%u devs=%u pipes=%u "
        "ctrl=%u/%u probe=%u commit=%u still=%u bulk=%u frames=%u aborts=%u open=%u close=%u\n",
        gUvcStats.stage, hcPwr, p0Pwr,
        static_cast<unsigned>(gUvcStats.hcPwrRc), static_cast<unsigned>(gUvcStats.p0PwrRc),
        static_cast<unsigned>(gUvcStats.p0ResetRc), static_cast<unsigned>(gUvcStats.p1ResetRc),
        static_cast<unsigned>(gUvcStats.d0PwrRc), static_cast<unsigned>(gUvcStats.d1PwrRc),
        gUvcStats.portsCreated, gUvcStats.devicesCreated, gUvcStats.pipesCreated,
        gUvcStats.ctrlReqs, gUvcStats.ctrlDone, gUvcStats.uvcProbeReqs, gUvcStats.uvcCommitReqs,
        gUvcStats.stillTriggers, gUvcStats.bulkReqs, gUvcStats.bulkFramesSent, gUvcStats.bulkAborts,
        gUvcStats.streamOpens, gUvcStats.streamCloses);
    return n > 0 ? (static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : cap - 1u) : 0u;
}
