// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi, SM8550) thin board adapter for UniXNU/QcomSdx70Baseband.
//
// Wires:
//   - /baseband (mav25, chip-id 0x001F30E1, num-sim-slots=2) & /chosen/coachz-baseband=1 in IODT
//   - Read-only UFS GPT EFS preload (modemst1, modemst2, fsc, fsg, up to 64 MiB each) + RAM write
//     overlay backed by RMTFS shared window 0x9c900000 (0x280000 bytes, zero flash writes!)
//   - Read-only UFS FAT modem_a / modem_b carrier/firmware volume + bounded 8x1 MiB RAM TFTP overlay
//   - APPS SMMU serialization via AppsSmmuLock (sm8550_apps_smmu_lock/unlock)
//   - Voice callbacks from AudioProbe (QcomCs35l41Audio VCPM routing)
//   - Unified GNSS LOC (QMI service 0x10) callbacks on the modem QRTR worker
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>

extern "C" {
#include "FatVolume.h"
#include "QcomSdx70Baseband.h"
#include "AppsSmmuLock.h"
}

extern "C" int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));
extern "C" int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));
extern "C" const struct qcom_sdx70_voice_callbacks *fuxi_audio_voice_callbacks(void) __attribute__((weak_import));

extern "C" {
volatile int32_t native_modem_probe_stats[8];
volatile uint32_t native_gnss_loc_stats[6];
}

namespace {

#ifndef CBS_CHIP_ID
#define CBS_CHIP_ID QCOM_SDX70_MAV25_CHIP_ID
#endif

constexpr uint64_t kRmtfsSharedPhys = 0x9c900000ULL;
constexpr uint32_t kRmtfsSharedSize = 0x00280000u;
constexpr uint32_t kRmtfsSectorBytes = 512u;
constexpr uint32_t kMaxRmtfsFiles = 4u;
constexpr uint32_t kMaxRmtfsBytes = 64u * 1024u * 1024u; // Allow full Xiaomi 13 modemst1/2/fsg without silent truncation

constexpr uint32_t kMaxTftpOverlaySlots = 8u;
constexpr uint32_t kMaxTftpOverlayBytes = 1u * 1024u * 1024u; // 1 MiB per transient /readwrite/ file

struct RmtfsSlot {
    const char *path;
    const char *partName;
    uint8_t *ram;
    uint32_t bytes;
    uint32_t sectors;
    bool loaded;
};

RmtfsSlot gRmtfsSlots[kMaxRmtfsFiles] = {
    {"/boot/modem_fs1", "modemst1", nullptr, 0, 0, false},
    {"/boot/modem_fs2", "modemst2", nullptr, 0, 0, false},
    {"/boot/modem_fsc", "fsc",      nullptr, 0, 0, false},
    {"/boot/modem_fsg", "fsg",      nullptr, 0, 0, false},
};

IOMemoryMap *gRmtfsMap = nullptr;
void *gRmtfsVirt = nullptr;

// ---- UFS FAT modem_b / modem_a reader ----
struct ModemFatPart {
    uint32_t lun;
    uint64_t first;
    uint64_t cachedLba;
    uint8_t block[4096];
};

IOLock *gFatLock = nullptr;
ModemFatPart *gFatPart = nullptr;
FatVolume *gFatVol = nullptr;
char gFatCachedName[128];
FatFile gFatCachedFile{};
bool gFatCachedValid = false;

int fatPartRead(void *ctx, uint64_t offset, void *to, size_t length) {
    auto *p = static_cast<ModemFatPart *>(ctx);
    auto *out = static_cast<uint8_t *>(to);
    while (length) {
        const uint64_t lba = offset / 4096u;
        const size_t within = static_cast<size_t>(offset % 4096u);
        if (!within && length >= 4096u) {
            const uint32_t n = (length / 4096u > 256u) ? 256u : static_cast<uint32_t>(length / 4096u);
            if (!native_ufs_part_read(p->lun, p->first + lba, n, out)) return EIO;
            out += static_cast<size_t>(n) * 4096u;
            offset += static_cast<uint64_t>(n) * 4096u;
            length -= static_cast<size_t>(n) * 4096u;
            continue;
        }
        if (p->cachedLba != lba) {
            p->cachedLba = UINT64_MAX;
            if (!native_ufs_part_read(p->lun, p->first + lba, 1, p->block)) return EIO;
            p->cachedLba = lba;
        }
        const size_t take = (4096u - within < length) ? (4096u - within) : length;
        memcpy(out, p->block + within, take);
        out += take; offset += take; length -= take;
    }
    return 0;
}

bool ensureModemFatLocked() {
    if (gFatVol) return true;
    if (!&native_ufs_part_find || !&native_ufs_part_read) return false;
    static const char *const kNames[2] = {"modem_a", "modem_b"};
    auto *p = static_cast<ModemFatPart *>(IOMallocZeroData(sizeof(ModemFatPart)));
    auto *v = static_cast<FatVolume *>(IOMallocZeroData(sizeof(FatVolume)));
    if (!p || !v) {
        if (p) IOFreeData(p, sizeof(ModemFatPart));
        if (v) IOFreeData(v, sizeof(FatVolume));
        return false;
    }
    bool mounted = false;
    for (unsigned i = 0; i < 2 && !mounted; ++i) {
        uint64_t blocks = 0;
        if (!native_ufs_part_find(kNames[i], &p->lun, &p->first, &blocks)) continue;
        p->cachedLba = UINT64_MAX;
        if (fat_mount(v, blocks * 4096ULL, fatPartRead, p) == 0) {
            FatFile probe{};
            if (fat_open(v, "image/modem.mdt", &probe) == 0) {
                mounted = true;
                IOLog("[fuxi-modem] mounted FAT partition %s (lun=%u first=%llu blocks=%llu)\n",
                      kNames[i], p->lun, (unsigned long long)p->first, (unsigned long long)blocks);
            }
        }
    }
    if (!mounted) {
        IOFreeData(p, sizeof(ModemFatPart));
        IOFreeData(v, sizeof(FatVolume));
        return false;
    }
    gFatPart = p;
    gFatVol = v;
    gFatCachedValid = false;
    return true;
}

// ---- RMTFS read-only GPT preload + RAM write overlay ----
bool preloadRmtfsPartitions() {
    if (!&native_ufs_part_find || !&native_ufs_part_read) return false;
    unsigned loadedCount = 0;
    for (unsigned i = 0; i < kMaxRmtfsFiles; ++i) {
        uint32_t lun = 0;
        uint64_t first = 0, blocks = 0;
        if (!native_ufs_part_find(gRmtfsSlots[i].partName, &lun, &first, &blocks) || !blocks)
            continue;
        const uint64_t rawBytes = blocks * 4096ULL;
        uint64_t bytes = rawBytes;
        if (bytes > kMaxRmtfsBytes) bytes = kMaxRmtfsBytes;
        auto *buf = static_cast<uint8_t *>(IOMallocData(static_cast<vm_size_t>(bytes)));
        if (!buf) continue;
        bool ok = true;
        const uint64_t totalBlocks = bytes / 4096ULL;
        for (uint64_t done = 0; done < totalBlocks; ) {
            const uint32_t chunk = (totalBlocks - done > 64u) ? 64u : static_cast<uint32_t>(totalBlocks - done);
            if (!native_ufs_part_read(lun, first + done, chunk, buf + done * 4096ULL)) {
                ok = false;
                break;
            }
            done += chunk;
        }
        if (ok) {
            gRmtfsSlots[i].ram = buf;
            gRmtfsSlots[i].bytes = static_cast<uint32_t>(bytes);
            gRmtfsSlots[i].sectors = static_cast<uint32_t>(bytes / kRmtfsSectorBytes);
            gRmtfsSlots[i].loaded = true;
            loadedCount++;
            IOLog("[fuxi-modem] rmtfs %s (%s): raw=%llu B loaded=%u B (%u sectors)\n",
                  gRmtfsSlots[i].path, gRmtfsSlots[i].partName,
                  (unsigned long long)rawBytes, gRmtfsSlots[i].bytes, gRmtfsSlots[i].sectors);
        } else {
            IOFreeData(buf, static_cast<vm_size_t>(bytes));
        }
    }
    native_modem_probe_stats[2] = static_cast<int32_t>(loadedCount);
    return loadedCount >= 2u;
}

int rmtfsOpen(void *, const char *path, uint32_t *fileId, uint32_t *sectors) {
    if (!path || !fileId || !sectors) return -EINVAL;
    for (unsigned i = 0; i < kMaxRmtfsFiles; ++i) {
        if (gRmtfsSlots[i].loaded && strcmp(path, gRmtfsSlots[i].path) == 0) {
            *fileId = i + 1u;
            *sectors = gRmtfsSlots[i].sectors;
            return 0;
        }
    }
    return -ENOENT;
}

int rmtfsRead(void *, uint32_t fileId, uint32_t sector, uint32_t count, uint64_t, void *dstVirt) {
    if (fileId < 1u || fileId > kMaxRmtfsFiles || !dstVirt) return -EINVAL;
    const RmtfsSlot &slot = gRmtfsSlots[fileId - 1u];
    if (!slot.loaded || !slot.ram) return -ENOENT;
    const uint64_t off = static_cast<uint64_t>(sector) * kRmtfsSectorBytes;
    const uint64_t len = static_cast<uint64_t>(count) * kRmtfsSectorBytes;
    if (off + len > slot.bytes) return -EINVAL;
    memcpy(dstVirt, slot.ram + off, static_cast<size_t>(len));
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int rmtfsWrite(void *, uint32_t fileId, uint32_t sector, uint32_t count, uint64_t, const void *srcVirt) {
    // Strictly RAM-only overlay: NEVER write back to raw UFS modemst1/2/fsc/fsg partitions.
    if (fileId < 1u || fileId > kMaxRmtfsFiles || !srcVirt) return -EINVAL;
    RmtfsSlot &slot = gRmtfsSlots[fileId - 1u];
    if (!slot.loaded || !slot.ram) return -ENOENT;
    const uint64_t off = static_cast<uint64_t>(sector) * kRmtfsSectorBytes;
    const uint64_t len = static_cast<uint64_t>(count) * kRmtfsSectorBytes;
    if (off + len > slot.bytes) return -EINVAL;
    memcpy(slot.ram + off, srcVirt, static_cast<size_t>(len));
    return 0;
}

void rmtfsClose(void *, uint32_t) {}

// ---- TFTP & Firmware FAT callbacks + bounded 8x1 MiB RAM /readwrite/ overlay ----
struct TftpOverlaySlot {
    char name[192];
    uint8_t *data;
    uint32_t size;
    uint32_t capacity;
};
TftpOverlaySlot gTftpOverlay[kMaxTftpOverlaySlots];

TftpOverlaySlot *findTftpOverlayLocked(const char *relPath) {
    if (!relPath || !relPath[0]) return nullptr;
    for (unsigned i = 0; i < kMaxTftpOverlaySlots; ++i) {
        if (gTftpOverlay[i].name[0] && strcmp(gTftpOverlay[i].name, relPath) == 0) {
            return &gTftpOverlay[i];
        }
    }
    return nullptr;
}

bool normalizeFatPath(const char *rel, char *out, size_t cap) {
    if (!rel || !out || cap < 8u) return false;
    while (*rel == '/') ++rel;
    if (!*rel) return false;
    // Strip Qualcomm modem TFTP/firmware mount prefixes left after QcomTftp removes /readonly/ etc.
    static const char *const kPrefixes[4] = {
        "firmware/image/",
        "vendor/firmware_mnt/image/",
        "vendor/firmware/",
        "firmware/",
    };
    for (unsigned i = 0; i < 4u; ++i) {
        const size_t plen = strlen(kPrefixes[i]);
        if (strncmp(rel, kPrefixes[i], plen) == 0) {
            rel += plen;
            break;
        }
    }
    // Reject path traversal
    for (const char *p = rel; *p; ++p) {
        if (p[0] == '.' && p[1] == '.' && (p == rel || p[-1] == '/') && (p[2] == '\0' || p[2] == '/'))
            return false;
        if (*p == '\\') return false;
    }
    int n;
    if (strncmp(rel, "image/", 6) == 0 || strncmp(rel, "IMAGE/", 6) == 0) {
        n = snprintf(out, cap, "%s", rel);
    } else {
        n = snprintf(out, cap, "image/%s", rel);
    }
    return n > 0 && static_cast<size_t>(n) < cap;
}

int tftpStat(void *, const char *relPath, uint32_t *sizeOut) {
    if (!relPath || !sizeOut || !gFatLock) return -EINVAL;
    IOLockLock(gFatLock);
    int rc = -ENOENT;
    if (TftpOverlaySlot *ov = findTftpOverlayLocked(relPath)) {
        *sizeOut = ov->size;
        native_modem_probe_stats[3] = native_modem_probe_stats[3] + 1;
        rc = 0;
    } else if (ensureModemFatLocked()) {
        FatFile f{};
        char path[256];
        if (normalizeFatPath(relPath, path, sizeof(path)) && fat_open(gFatVol, path, &f) == 0) {
            *sizeOut = f.size;
            native_modem_probe_stats[3] = native_modem_probe_stats[3] + 1;
            rc = 0;
        } else if (fat_open(gFatVol, relPath, &f) == 0) {
            *sizeOut = f.size;
            native_modem_probe_stats[3] = native_modem_probe_stats[3] + 1;
            rc = 0;
        } else {
            native_modem_probe_stats[5] = native_modem_probe_stats[5] + 1;
        }
    }
    IOLockUnlock(gFatLock);
    return rc;
}

int tftpRead(void *, const char *relPath, uint32_t offset, void *dst, uint32_t length, uint32_t *readOut) {
    if (!relPath || (!dst && length) || !gFatLock) return -EINVAL;
    if (readOut) *readOut = 0;
    IOLockLock(gFatLock);
    int rc = -ENOENT;
    if (TftpOverlaySlot *ov = findTftpOverlayLocked(relPath)) {
        if (offset >= ov->size) {
            rc = 0;
        } else {
            const uint32_t take = (ov->size - offset < length) ? (ov->size - offset) : length;
            if (take && ov->data) memcpy(dst, ov->data + offset, take);
            if (readOut) *readOut = take;
            rc = 0;
        }
    } else if (ensureModemFatLocked()) {
        FatFile f{};
        char path[256];
        bool ok = (normalizeFatPath(relPath, path, sizeof(path)) && fat_open(gFatVol, path, &f) == 0);
        if (!ok) ok = (fat_open(gFatVol, relPath, &f) == 0);
        if (ok) {
            if (offset >= f.size) {
                rc = 0;
            } else {
                const uint32_t take = (f.size - offset < length) ? (f.size - offset) : length;
                if (fat_read(gFatVol, &f, offset, dst, take) == 0) {
                    if (readOut) *readOut = take;
                    rc = 0;
                } else {
                    rc = -EIO;
                }
            }
        }
    }
    IOLockUnlock(gFatLock);
    return rc;
}

int tftpWrite(void *, const char *relPath, uint32_t offset, const void *src, uint32_t length) {
    // RAM-only bounded overlay (8 slots x 1 MiB) so MPSS /readwrite/mcfg.tmp writes read back cleanly
    // without ever touching raw UFS modem partitions.
    if (!relPath || !relPath[0] || (!src && length) || !gFatLock) return -EINVAL;
    if (strlen(relPath) >= sizeof(gTftpOverlay[0].name)) return -ENAMETOOLONG;
    if (offset > kMaxTftpOverlayBytes || length > kMaxTftpOverlayBytes - offset) return -EFBIG;
    IOLockLock(gFatLock);
    int rc = 0;
    TftpOverlaySlot *ov = findTftpOverlayLocked(relPath);
    if (!ov) {
        for (unsigned i = 0; i < kMaxTftpOverlaySlots; ++i) {
            if (!gTftpOverlay[i].name[0]) {
                ov = &gTftpOverlay[i];
                strlcpy(ov->name, relPath, sizeof(ov->name));
                ov->size = 0;
                break;
            }
        }
    }
    if (!ov) {
        rc = -ENOSPC;
    } else {
        if (offset == 0u) ov->size = 0u;
        const uint32_t end = offset + length;
        if (end > ov->capacity) {
            uint32_t want = ov->capacity ? ov->capacity : 4096u;
            while (want < end) want = (want > kMaxTftpOverlayBytes / 2u) ? kMaxTftpOverlayBytes : (want * 2u);
            auto *buf = static_cast<uint8_t *>(IOMallocZeroData(want));
            if (!buf) {
                rc = -ENOMEM;
            } else {
                if (ov->data && ov->size) memcpy(buf, ov->data, ov->size);
                if (ov->data) IOFreeData(ov->data, ov->capacity);
                ov->data = buf;
                ov->capacity = want;
            }
        }
        if (rc == 0) {
            if (length && ov->data) memcpy(ov->data + offset, src, length);
            if (end > ov->size) ov->size = end;
            native_modem_probe_stats[4] = native_modem_probe_stats[4] + 1;
        }
    }
    IOLockUnlock(gFatLock);
    return rc;
}

int tftpUnlink(void *, const char *relPath) {
    if (!relPath || !relPath[0] || !gFatLock) return -EINVAL;
    IOLockLock(gFatLock);
    int rc = -ENOENT;
    if (TftpOverlaySlot *ov = findTftpOverlayLocked(relPath)) {
        if (ov->data && ov->capacity) IOFreeData(ov->data, ov->capacity);
        ov->data = nullptr;
        ov->size = 0;
        ov->capacity = 0;
        ov->name[0] = '\0';
        rc = 0;
    }
    IOLockUnlock(gFatLock);
    return rc;
}

int fwReadFile(void *, const char *name, void *dst, size_t maxBytes, size_t *outBytes) {
    if (!name || !dst || !outBytes || !gFatLock) return -EINVAL;
    *outBytes = 0;
    IOLockLock(gFatLock);
    int rc = -ENOENT;
    if (ensureModemFatLocked()) {
        FatFile f{};
        char path[256];
        if (normalizeFatPath(name, path, sizeof(path)) && fat_open(gFatVol, path, &f) == 0) {
            if (f.size > maxBytes) {
                rc = -EFBIG;
            } else if (fat_read(gFatVol, &f, 0, dst, f.size) == 0) {
                *outBytes = f.size;
                rc = 0;
            } else {
                rc = -EIO;
            }
        }
    }
    IOLockUnlock(gFatLock);
    return rc;
}

int fwStatFile(void *, const char *name, uint64_t *sizeOut) {
    if (!name || !sizeOut || !gFatLock) return -EINVAL;
    *sizeOut = 0;
    IOLockLock(gFatLock);
    int rc = -ENOENT;
    if (ensureModemFatLocked()) {
        char path[256];
        if (normalizeFatPath(name, path, sizeof(path))) {
            if (gFatCachedValid && strcmp(gFatCachedName, path) == 0) {
                *sizeOut = gFatCachedFile.size;
                rc = 0;
            } else if (fat_open(gFatVol, path, &gFatCachedFile) == 0) {
                strlcpy(gFatCachedName, path, sizeof(gFatCachedName));
                gFatCachedValid = true;
                *sizeOut = gFatCachedFile.size;
                rc = 0;
            }
        }
    }
    IOLockUnlock(gFatLock);
    return rc;
}

int fwReadRange(void *, const char *name, uint64_t offset, void *dst, size_t length) {
    if (!name || (!dst && length) || !gFatLock) return -EINVAL;
    IOLockLock(gFatLock);
    int rc = -ENOENT;
    if (ensureModemFatLocked()) {
        char path[256];
        if (normalizeFatPath(name, path, sizeof(path))) {
            if (!gFatCachedValid || strcmp(gFatCachedName, path) != 0) {
                if (fat_open(gFatVol, path, &gFatCachedFile) == 0) {
                    strlcpy(gFatCachedName, path, sizeof(gFatCachedName));
                    gFatCachedValid = true;
                } else {
                    gFatCachedValid = false;
                }
            }
            if (gFatCachedValid) {
                if (offset > gFatCachedFile.size || length > gFatCachedFile.size - offset) {
                    rc = -EINVAL;
                } else if (fat_read(gFatVol, &gFatCachedFile, static_cast<uint32_t>(offset), dst, length) == 0) {
                    rc = 0;
                } else {
                    rc = -EIO;
                }
            }
        }
    }
    IOLockUnlock(gFatLock);
    return rc;
}

bool smmuLockCb(void *) { return sm8550_apps_smmu_lock(); }
void smmuUnlockCb(void *) { sm8550_apps_smmu_unlock(); }

// ---- Unified GNSS LOC (QMI service 0x10) callbacks ----
volatile bool gGnssDisplayOn = true;

void onLocServer(void *, uint32_t instance, uint32_t node, uint32_t port, bool present) {
    native_gnss_loc_stats[0] = present ? 1u : 0u;
    native_gnss_loc_stats[1] = instance;
    native_gnss_loc_stats[2] = node;
    native_gnss_loc_stats[3] = port;
    IOLog("[fuxi-gnss] LOC(0x10) %s inst=0x%x node=%u port=%u\n",
          present ? "up" : "down", instance, node, port);
}

void onLocData(void *, uint32_t srcNode, uint32_t srcPort, const uint8_t *, uint32_t length) {
    (void)srcNode; (void)srcPort;
    native_gnss_loc_stats[4] = native_gnss_loc_stats[4] + 1u;
    native_gnss_loc_stats[5] = length;
}

// ---- IODT /baseband (Mav25) & /chosen/coachz-baseband properties ----
void publishBasebandDtNodes() {
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        const uint32_t one = 1u;
        if (OSData *flag = OSData::withBytes(&one, sizeof(one))) {
            chosen->setProperty("coachz-baseband", flag);
            flag->release();
        }
        chosen->release();
    }
    IORegistryEntry *dtRoot = IORegistryEntry::fromPath("/", gIODTPlane);
    if (!dtRoot) return;
    IORegistryEntry *existing = dtRoot->childFromPath("baseband", gIODTPlane);
    if (existing) {
        existing->release();
        dtRoot->release();
        return;
    }
    IORegistryEntry *bb = OSTypeAlloc(IORegistryEntry);
    if (bb && bb->init()) {
        bb->setName("baseband", gIODTPlane);
        static const char kCompat[] = "baseband,n41";
        static const char kModel[]  = "mav25";
        static const char kTransport[] = "pcie";
        const uint32_t chipId = CBS_CHIP_ID;
        const uint32_t bbClass = 3u;
        const uint32_t imeisv = 13u;
        const uint32_t defaultOptions = 4u;
        const uint32_t simSlots = 2u;
        const uint8_t zeroImei[32] = {};
        const uint8_t zeroRegionSku[64] = {};
        if (OSData *d = OSData::withBytes(kCompat, sizeof(kCompat))) { bb->setProperty("compatible", d); d->release(); }
        if (OSData *d = OSData::withBytes(kModel, sizeof(kModel))) { bb->setProperty("model", d); bb->setProperty("baseband-chipset", d); d->release(); }
        if (OSData *d = OSData::withBytes(kTransport, sizeof(kTransport))) { bb->setProperty("transport", d); d->release(); }
        if (OSData *d = OSData::withBytes(&chipId, sizeof(chipId))) { bb->setProperty("chip-id", d); bb->setProperty("baseband-chip-id", d); d->release(); }
        if (OSData *d = OSData::withBytes(&bbClass, sizeof(bbClass))) { bb->setProperty("class", d); d->release(); }
        if (OSData *d = OSData::withBytes(&imeisv, sizeof(imeisv))) { bb->setProperty("imeisv", d); d->release(); }
        if (OSData *d = OSData::withBytes(&defaultOptions, sizeof(defaultOptions))) { bb->setProperty("default-options", d); d->release(); }
        if (OSData *d = OSData::withBytes(&simSlots, sizeof(simSlots))) { bb->setProperty("num-sim-slots", d); d->release(); }
        if (OSData *d = OSData::withBytes(zeroImei, sizeof(zeroImei))) { bb->setProperty("device-imei", d); d->release(); }
        if (OSData *d = OSData::withBytes(zeroRegionSku, sizeof(zeroRegionSku))) { bb->setProperty("region-sku", d); d->release(); }
        (void)bb->attachToParent(dtRoot, gIODTPlane);
    }
    OSSafeReleaseNULL(bb);
    dtRoot->release();
}

void modemThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "fuxi-modem");
    native_modem_probe_stats[0] = 1;

    // Wait for UFS block storage and ADSP settle before loading MPSS firmware & EFS.
    for (unsigned tries = 0; tries < 120; ++tries) {
        if (&native_ufs_part_find) {
            uint32_t lun = 0; uint64_t first = 0, blocks = 0;
            if (native_ufs_part_find("modem_b", &lun, &first, &blocks) ||
                native_ufs_part_find("modem_a", &lun, &first, &blocks))
                break;
        }
        IOSleep(500);
    }

    if (!gFatLock) gFatLock = IOLockAlloc();
    IODeviceMemory *rmtMem = IODeviceMemory::withRange(kRmtfsSharedPhys, kRmtfsSharedSize);
    if (rmtMem) {
        gRmtfsMap = rmtMem->map(kIOMapAnywhere | kIOMapWriteCombineCache);
        rmtMem->release();
    }
    gRmtfsVirt = gRmtfsMap ? reinterpret_cast<void *>(gRmtfsMap->getVirtualAddress()) : nullptr;
    if (!gFatLock || !gRmtfsVirt) {
        native_modem_probe_stats[0] = -2;
        IOLog("[fuxi-modem] RMTFS shared window map failed\n");
        thread_terminate(current_thread());
        return;
    }

    if (!preloadRmtfsPartitions()) {
        native_modem_probe_stats[0] = -3;
        IOLog("[fuxi-modem] EFS GPT preload incomplete (loaded=%d)\n", native_modem_probe_stats[2]);
    }

    qcom_sdx70_config cfg = {};
    cfg.rmtfs.shared_phys = kRmtfsSharedPhys;
    cfg.rmtfs.shared_size = kRmtfsSharedSize;
    cfg.rmtfs.shared_virt = gRmtfsVirt;
    cfg.rmtfs.open_file = rmtfsOpen;
    cfg.rmtfs.read_sectors = rmtfsRead;
    cfg.rmtfs.write_sectors = rmtfsWrite;
    cfg.rmtfs.close_file = rmtfsClose;

    cfg.tftp.stat_file = tftpStat;
    cfg.tftp.read_file = tftpRead;
    cfg.tftp.write_file = tftpWrite;
    cfg.tftp.unlink_file = tftpUnlink;

    cfg.fw.read_file = fwReadFile;
    cfg.fw.stat_file = fwStatFile;
    cfg.fw.read_range = fwReadRange;

    cfg.smmu.lock = smmuLockCb;
    cfg.smmu.unlock = smmuUnlockCb;

    if (&fuxi_audio_voice_callbacks) {
        if (const struct qcom_sdx70_voice_callbacks *vcb = fuxi_audio_voice_callbacks())
            cfg.voice = *vcb;
    }

    cfg.gnss.on_loc_server = onLocServer;
    cfg.gnss.on_loc_data = onLocData;

    cfg.smmu_output_bits = 0; // auto from SMMU_IDR2
    cfg.cbs_chip_id = CBS_CHIP_ID;
    cfg.enable_ims_sim2 = true;
    cfg.enable_wan = true;

    native_modem_probe_stats[0] = 2;
    const int rc = qcom_sdx70_start(&cfg);
    native_modem_probe_stats[1] = rc;
    native_modem_probe_stats[0] = (rc == 0) ? 3 : -4;
    IOLog("[fuxi-modem] qcom_sdx70_start rc=%d efs=%d\n", rc, native_modem_probe_stats[2]);
    thread_terminate(current_thread());
}

}  // namespace

extern "C" void fuxi_gnss_display_power(bool on) {
    __atomic_store_n(&gGnssDisplayOn, on, __ATOMIC_RELEASE);
}

extern "C" void fuxi_modem_probe(void) {
    unsigned enabled = 1;
    PE_parse_boot_argn("modem", &enabled, sizeof(enabled));
    if (!enabled || native_modem_probe_stats[0]) return;
    publishBasebandDtNodes();
    thread_t thread = nullptr;
    if (kernel_thread_start(modemThread, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        native_modem_probe_stats[0] = -1;
    }
}
