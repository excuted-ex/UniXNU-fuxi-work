/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * CameraProbe.cpp - Board entry point for Xiaomi 13 (fuxi) SM8550 cameras (drivers/FuxiCamera).
 *
 * Enabled by default (cam=1; pass cam=0 to disable). Runs asynchronously so boot is never blocked,
 * probes all 4 physical sensors (IMX800 rear wide, OV13B10 rear ultrawide, S5K3K1 rear 3.2x tele,
 * OV32C front) plus factory EEPROM/VCM/OIS in kernel space, publishes the V57AP-aligned
 * IODeviceTree:/arm-io/isp nub for MobileGestalt and AppleH16CamIn, registers the pure-kernel
 * AppleH16CamIn / AppleH16CamInUserClient bridge (FuxiAppleH16CamIn.cpp), and provides the
 * TrustZone PIL PAS_ID=0x21 loader (fuxi_cam_load_icp_pil / fuxi_cam_shutdown_icp_pil) for
 * signed Xiaomi CAMERA_ICP.mbn in camera_region@9b300000 (8 MiB). Virtual UVC stays opt-in via
 * cam-uvc=1.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include "FuxiAppleH16Abi.h"
#include "FuxiAppleH16CamIn.h"
#include "FuxiMmRails.h"
#include "QcomCameraDarwin.h"

extern "C" {
#include "QcomMdt.h"
#include "QcomScm.h"
#include "ShengScm.h"
int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
extern volatile int native_gpu_addon_stage;
void fuxi_uvc_start(void) __attribute__((weak_import));
/* [0] loaded (0/1), [1] last rc, [2] last failed SCM x0, [3] last failed SCM x1,
 * [4] loaded span bytes, [5] successful loads, [6] shutdowns, [7] metadata bytes. */
volatile int32_t native_cam_pil_stats[8];
}

namespace {

/* Verified against dts/fuxi.dts (camera_region@9b300000, 8 MiB) and live hardware dmesg.
 * Low < 4 GiB PAS metadata slot sits immediately after VideoProbe's kVpuLowMetaBase
 * (0x81485000..0x81495000), well below xbl_dt_log_merged (0x81a00000) and outside XNU DRAM. */
constexpr uint64_t kCamCarveout     = 0x9b300000ull;
constexpr uint64_t kCamCarveoutSize = 0x00800000ull;
constexpr uint64_t kCamLowMetaBase  = 0x81495000ull;
constexpr uint64_t kCamLowMetaSpan  = 0x00010000ull;
constexpr uint32_t kCamIcpPasId     = 0x21u;
const char kCamIcpFirmware[]        = "/private/var/ngpu/firmware/qcom/sm8550/fuxi/CAMERA_ICP.mbn";

struct CamWindow {
    IOMemoryMap *map;
    volatile uint8_t *va;
    uint64_t size;
};

struct CamScmResult {
    int64_t x0;
    uint64_t x1;
};

IOLock *gIcpPilLock = nullptr;
bool gIcpPilLoaded = false;
uint32_t gIcpPilSpan = 0u;

bool mapCamWindow(CamWindow &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapWriteCombineCache)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    w.size = size;
    return w.va != nullptr;
}

void unmapCamWindow(CamWindow &w)
{
    if (w.map) w.map->release();
    w = {};
}

void camBarrier()
{
    __asm__ volatile("dsb sy" ::: "memory");
}

void cleanToPoc(const volatile void *start, size_t length)
{
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4u) << ((ctr >> 16) & 15u);
    const uintptr_t begin = reinterpret_cast<uintptr_t>(start) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(start) + length;
    for (uintptr_t a = begin; a < end; a += line) {
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    }
    camBarrier();
}

/* On fuxi gDramBase is 0x8c0000000, so low DRAM / PIL carveouts (0x81495000, 0x9b300000) map as
 * Device-GRE where DC ZVA (bzero) and unaligned overlapping STP/STR (memcpy) fault on ARMv8. */
void copyToDevice(volatile uint8_t *dst, const uint8_t *src, size_t len)
{
    for (; len && (reinterpret_cast<uintptr_t>(dst) & 7u); --len) *dst++ = *src++;
    for (; len >= 8u; len -= 8u, dst += 8u, src += 8u) {
        uint64_t word = 0;
        memcpy(&word, src, sizeof(word));
        *reinterpret_cast<volatile uint64_t *>(dst) = word;
    }
    for (; len; --len) *dst++ = *src++;
}

void zeroDevice(volatile uint8_t *dst, size_t len)
{
    for (; len && (reinterpret_cast<uintptr_t>(dst) & 7u); --len) *dst++ = 0;
    for (; len >= 8u; len -= 8u, dst += 8u) *reinterpret_cast<volatile uint64_t *>(dst) = 0;
    for (; len; --len) *dst++ = 0;
}

CamScmResult camScm(uint32_t svc, uint32_t command, unsigned count,
                    uint64_t a, uint64_t b, uint64_t c, uint64_t d, unsigned rwSecond = 0u)
{
    CamScmResult result = {-1, 0};
    const uint32_t baseArginfo = qcom_scm_args(count, 0u, rwSecond ? QCOM_SCM_RW : 0u, 0u);
    const uint64_t baseFn = qcom_scm_fn(svc, command);
    for (unsigned busy = 0; busy < 20u; ++busy) {
        uint64_t function = baseFn, session = 0;
        uint32_t curArginfo = baseArginfo;
        uint64_t curA = a, curB = b, curC = c, curD = d;
        sheng_scm_lock();
        for (unsigned resumes = 0;;) {
            register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = curArginfo,
                              x2 __asm__("x2") = curA, x3 __asm__("x3") = curB,
                              x4 __asm__("x4") = curC, x5 __asm__("x5") = curD,
                              x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0"
                             : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            result = {static_cast<int64_t>(x0), x1};
            if (static_cast<int64_t>(x0) == QCOM_SCM_INTERRUPTED && ++resumes <= 100000u) {
                function = QCOM_SCM_INTERRUPTED;
                session = x6;
                continue;
            }
            if (static_cast<int64_t>(x0) == 3 /* QCOM_SCM_WAITQ_WAKE */ && ++resumes <= 100000u) {
                function = (1u << 30) | (2u << 24) | (0x24u << 8) | 0x01u;
                curArginfo = 1u;
                curA = x2 & 0xffffffffu;
                curB = curC = curD = 0;
                session = 0;
                continue;
            }
            break;
        }
        sheng_scm_unlock();
        if (result.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    if (result.x0 != 0 || result.x1 != 0) {
        native_cam_pil_stats[2] = static_cast<int32_t>(result.x0);
        native_cam_pil_stats[3] = static_cast<int32_t>(result.x1);
    }
    return result;
}

bool camScmOk(const CamScmResult &r)
{
    return r.x0 == 0 && r.x1 == 0;
}

int camFwRead(void *context, uint64_t offset, void *to, size_t length)
{
    return sheng_fw_read(context, offset, to, length);
}

int loadIcpPilLocked(uint64_t *out_fw_pa, uint32_t *out_fw_bytes)
{
    if (gIcpPilLoaded) {
        if (out_fw_pa) *out_fw_pa = kCamCarveout;
        if (out_fw_bytes) *out_fw_bytes = gIcpPilSpan;
        native_cam_pil_stats[1] = 0;
        return 0;
    }
    if (native_gpu_addon_stage < 1) {
        native_cam_pil_stats[1] = -EAGAIN;
        return -EAGAIN;
    }

    void *file = nullptr;
    uint64_t size = 0;
    int rc = sheng_fw_open(kCamIcpFirmware, &file, &size);
    if (rc != 0) {
        native_cam_pil_stats[1] = -rc;
        return -rc;
    }

    QcomMdtImage *image = IOMallocType(QcomMdtImage);
    CamWindow metaWin = {};
    CamWindow region = {};
    uint64_t span = 0;
    uint64_t metaBytes = 0;
    bool pasInitialized = false;

    rc = image ? (qcom_mdt_parse(image, size, camFwRead, file) ? -EINVAL : 0) : -ENOMEM;
    if (!rc) {
        span = qcom_mdt_span(image);
        metaBytes = qcom_mdt_metadata_size(image);
        native_cam_pil_stats[7] = static_cast<int32_t>(metaBytes);
        if (!span || span > kCamCarveoutSize) rc = -EINVAL;
    }
    const uint64_t occupied = (metaBytes + 4095ull) & ~4095ull;
    if (!rc && (!metaBytes || occupied > kCamLowMetaSpan)) rc = -EINVAL;
    if (!rc && !mapCamWindow(metaWin, kCamLowMetaBase, occupied, kIOMapWriteCombineCache)) rc = -ENOMEM;
    if (!rc) {
        uint8_t *tmp = static_cast<uint8_t *>(IOMallocData(static_cast<size_t>(metaBytes)));
        if (!tmp) {
            rc = -ENOMEM;
        } else {
            if (qcom_mdt_metadata(image, camFwRead, file, tmp, metaBytes)) {
                rc = -EIO;
            } else {
                zeroDevice(metaWin.va, static_cast<size_t>(occupied));
                copyToDevice(metaWin.va, tmp, static_cast<size_t>(metaBytes));
                cleanToPoc(metaWin.va, static_cast<size_t>(occupied));
            }
            IOFreeData(tmp, static_cast<size_t>(metaBytes));
        }
    }

    if (!rc) {
        const CamScmResult initRes = camScm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE, 2u,
                                            kCamIcpPasId, kCamLowMetaBase, 0, 0, 1u);
        if (!camScmOk(initRes)) rc = -EIO;
    }
    if (!rc && image->relocatable) {
        const CamScmResult memRes = camScm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, 3u,
                                           kCamIcpPasId, kCamCarveout, span, 0);
        if (!camScmOk(memRes)) rc = -EIO;
    }
    pasInitialized = (rc == 0);

    if (!rc && !mapCamWindow(region, kCamCarveout, kCamCarveoutSize, kIOMapWriteCombineCache)) rc = -ENOMEM;
    constexpr size_t kChunk = 256u * 1024u;
    uint8_t *bounce = rc ? nullptr : static_cast<uint8_t *>(IOMallocData(kChunk));
    if (!rc && !bounce) rc = -ENOMEM;
    for (unsigned i = 0; !rc && i < image->count; ++i) {
        const QcomMdtSegment &s = image->segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(image, i, kCamCarveout, kCamCarveoutSize, &at)) {
            rc = -EINVAL;
            break;
        }
        volatile uint8_t *to = region.va + at;
        for (uint64_t done = 0; !rc && done < s.file_size;) {
            const size_t n = (s.file_size - done < kChunk) ? static_cast<size_t>(s.file_size - done) : kChunk;
            if (sheng_fw_read(file, s.file_offset + done, bounce, n)) {
                rc = -EIO;
                break;
            }
            copyToDevice(to + done, bounce, n);
            done += n;
        }
        if (!rc && s.memory_size > s.file_size) {
            zeroDevice(to + s.file_size, static_cast<size_t>(s.memory_size - s.file_size));
        }
    }
    if (!rc) {
        cleanToPoc(region.va, static_cast<size_t>(span));
        camBarrier();
    }
    if (bounce) IOFreeData(bounce, kChunk);
    unmapCamWindow(region);

    if (!rc) {
        const CamScmResult authRes = camScm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET, 1u,
                                            kCamIcpPasId, 0, 0, 0);
        if (!camScmOk(authRes)) rc = -EIO;
    }
    if (rc && pasInitialized) {
        (void)camScm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1u, kCamIcpPasId, 0, 0, 0);
    }

    unmapCamWindow(metaWin);
    if (image) IOFreeType(image, QcomMdtImage);
    sheng_fw_close(file);

    native_cam_pil_stats[1] = rc;
    if (rc == 0) {
        gIcpPilLoaded = true;
        gIcpPilSpan = static_cast<uint32_t>(span);
        native_cam_pil_stats[0] = 1;
        native_cam_pil_stats[4] = static_cast<int32_t>(span);
        native_cam_pil_stats[5] = native_cam_pil_stats[5] + 1;
        if (out_fw_pa) *out_fw_pa = kCamCarveout;
        if (out_fw_bytes) *out_fw_bytes = gIcpPilSpan;
    }
    IOLog("[fuxi-cam] icp pil pas=%#x pa=%#llx span=%#llx meta=%llu rc=%d scm=(%d,%#x)\n",
          kCamIcpPasId, static_cast<unsigned long long>(kCamCarveout),
          static_cast<unsigned long long>(span), static_cast<unsigned long long>(metaBytes),
          rc, static_cast<int>(native_cam_pil_stats[2]), static_cast<unsigned>(native_cam_pil_stats[3]));
    return rc;
}

void publishIspPresenceNode(const QcomCameraInfo &info)
{
    const bool hasRear = (info.rear_probed != 0u || info.ultra_probed != 0u || info.tele_probed != 0u);
    const bool hasFront = (info.front_probed != 0u);
    if (!hasRear && !hasFront) return;

    IORegistryEntry *armIo = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (!armIo) return;

    IORegistryEntry *isp = IORegistryEntry::fromPath("/arm-io/isp", gIODTPlane);
    if (!isp) {
        IOService *nub = new IOService;
        OSDictionary *dict = OSDictionary::withCapacity(8);
        if (nub && dict && nub->init(dict)) {
            nub->setName("isp");
            nub->setName("isp", gIODTPlane);
            IOService *platform = IOService::getPlatform();
            if (platform) {
                (void)nub->attach(platform);
                (void)nub->start(platform);
            }
            if (nub->attachToParent(armIo, gIODTPlane)) {
                isp = nub;
            } else {
                nub->release();
            }
        } else if (nub) {
            nub->release();
        }
        if (dict) dict->release();
    }

    if (isp) {
        const uint32_t one = 1u;
        unsigned plat = FUXI_H16_PLATFORM_V57;
        if (!PE_parse_boot_argn("h16-plat", &plat, sizeof(plat))) {
            (void)PE_parse_boot_argn("camPlatform", &plat, sizeof(plat));
        }
        const uint32_t sensorType = static_cast<uint32_t>(plat);
        static const char kCompat[] = "isp,isp-generic-ex\0isp,s5l8960x";
        static const char kDevType[] = "isp";
        static const char kRole[] = "ISP";

        if (OSData *d = OSData::withBytes(kCompat, sizeof(kCompat))) {
            isp->setProperty("compatible", d);
            d->release();
        }
        if (OSData *d = OSData::withBytes(kDevType, sizeof(kDevType))) {
            isp->setProperty("device_type", d);
            d->release();
        }
        if (OSData *d = OSData::withBytes(kRole, sizeof(kRole))) {
            isp->setProperty("role", d);
            d->release();
        }
        if (OSData *d = OSData::withBytes(&sensorType, sizeof(sensorType))) {
            isp->setProperty("sensor-type", d);
            d->release();
        }
        if (hasRear) {
            if (OSData *d = OSData::withBytes(&one, sizeof(one))) {
                isp->setProperty("camera-rear", d);
                d->release();
            }
        }
        if (hasFront) {
            if (OSData *d = OSData::withBytes(&one, sizeof(one))) {
                isp->setProperty("camera-front", d);
                d->release();
            }
        }
        if (OSData *d = OSData::withBytes(&one, sizeof(one))) {
            isp->setProperty("face-detection-support", d);
            d->release();
        }
        if (info.rear_probed != 0u || info.tele_probed != 0u) {
            if (OSData *d = OSData::withBytes(&one, sizeof(one))) {
                isp->setProperty("has-sphere", d);
                d->release();
            }
        }
        isp->release();
    }
    armIo->release();
}

IOLock *ensurePilLock()
{
    IOLock *lk = __atomic_load_n(&gIcpPilLock, __ATOMIC_ACQUIRE);
    if (lk) return lk;
    IOLock *fresh = IOLockAlloc();
    if (!fresh) return nullptr;
    IOLock *expected = nullptr;
    if (!__atomic_compare_exchange_n(&gIcpPilLock, &expected, fresh, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        IOLockFree(fresh);
        return expected;
    }
    return fresh;
}

void cameraWorker(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "fuxi-camera");
    unsigned uvcEnabled = 0;
    PE_parse_boot_argn("cam-uvc", &uvcEnabled, sizeof(uvcEnabled));
    unsigned h16Enabled = 1;
    PE_parse_boot_argn("cam-h16", &h16Enabled, sizeof(h16Enabled));

    /* Let platform / IOSurfaceRoot settle before registering AppleH16CamIn (longer only if Virtual UVC enabled). */
    IOSleep(uvcEnabled ? 4500u : 1500u);
    /* Bracket boot probe with shared FuxiMmRails refcount so MMCX/MXC/MM1 drop cleanly to 0
     * once qcom_camera_probe() finishes and enters idle collapse (unless VideoProbe is active). */
    const bool railHeld = (fuxi_mm_rail_get(FUXI_MM_CLIENT_CAMERA) == 0);
    const int rc = qcom_camera_probe();
    if (railHeld) {
        fuxi_mm_rail_put(FUXI_MM_CLIENT_CAMERA);
    }
    QcomCameraInfo info{};
    qcom_camera_get_info(&info);
    IOLog("[fuxi-cam] probe rc=%d err=%d cci=(%#x,%#x) wide=%u(%#x) ultra=%u(%#x) tele=%u(%#x) front=%u(%#x)\n",
          rc, info.bringup_error, info.cci0_ver, info.cci1_ver,
          info.rear_probed, info.rear_chip_id,
          info.ultra_probed, info.ultra_chip_id,
          info.tele_probed, info.tele_chip_id,
          info.front_probed, info.front_chip_id);
    if (rc == 0) {
        publishIspPresenceNode(info);
        if (h16Enabled) {
            fuxi_apple_h16_camin_start();
        }
        if (uvcEnabled && &fuxi_uvc_start) {
            fuxi_uvc_start();
        }
    }
    thread_terminate(current_thread());
}
}  // namespace

extern "C" int fuxi_cam_load_icp_pil(uint64_t *out_fw_pa, uint32_t *out_fw_bytes)
{
    IOLock *lk = ensurePilLock();
    if (!lk) {
        native_cam_pil_stats[1] = -ENOMEM;
        return -ENOMEM;
    }
    IOLockLock(lk);
    const int rc = loadIcpPilLocked(out_fw_pa, out_fw_bytes);
    IOLockUnlock(lk);
    return rc;
}

extern "C" void fuxi_cam_shutdown_icp_pil(void)
{
    IOLock *lk = ensurePilLock();
    if (!lk) return;
    IOLockLock(lk);
    if (gIcpPilLoaded) {
        (void)camScm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1u, kCamIcpPasId, 0, 0, 0);
        gIcpPilLoaded = false;
        gIcpPilSpan = 0u;
        native_cam_pil_stats[0] = 0;
        native_cam_pil_stats[6] = native_cam_pil_stats[6] + 1;
    }
    IOLockUnlock(lk);
}

extern "C" void fuxi_camera_probe(void)
{
    unsigned enabled = 1;
    PE_parse_boot_argn("cam", &enabled, sizeof(enabled));
    if (!enabled) return;
    (void)ensurePilLock();
    thread_t thread = nullptr;
    if (kernel_thread_start(cameraWorker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    }
}
