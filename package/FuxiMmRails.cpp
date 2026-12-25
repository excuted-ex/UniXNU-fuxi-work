/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared refcounted SM8550 MMCX/MXC/MM1 RPMh rail controller for VideoProbe (QcomIris) and FuxiCamera.
 * Raises mxc.lvl=NOM, mmcx.lvl=NOM, MM1=1 on 0 -> 1 client transition. On 1 -> 0 client transition,
 * ONLY gates off MM1=0 and NEVER lowers mmcx.lvl or mxc.lvl because on SM8550
 * disp_cc_mdss_core_gdsc (DPU9 + DSI0) is supplied by pm_v6e_s1_level (mmcx.lvl / mxc.lvl).
 * Matches UniXNU-sheng/package/VideoProbe.cpp ("the votes are never lowered").
 * Serialized under AppsSmmuLock on TCS 2. */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <sys/errno.h>
#include <string.h>
#include "AppsSmmuLock.h"
#include "FuxiMmRails.h"
extern "C" {
#include "QcomRpmh.h"
}

namespace {
constexpr uint64_t kRscBase = 0x17a20000ull;
constexpr uint64_t kRscSize = 0x10000ull;
constexpr uint64_t kCmdDbBase = 0x81c60000ull;
constexpr uint64_t kCmdDbSize = 0x20000ull;
constexpr uint32_t kRscTcsOffset = 0xd00u;
constexpr unsigned kOwnedTcs = 2u;       // Shared under AppsSmmuLock with CpuFreq/Audio/SDX70
constexpr uint32_t kLevelNominal = 256u; // RPMH_REGULATOR_LEVEL_NOM

struct MmWindow {
    IOMemoryMap *map;
    volatile uint8_t *va;
};

struct MmRailsCtx {
    MmWindow rsc;
    QcomRscLayout layout;
    uint32_t mmcxAddr;
    uint32_t mmcxNom;
    uint32_t mxcAddr;
    uint32_t mxcNom;
    uint32_t mm1Addr;
    bool initialized;
    FuxiMmRailState state;
} gMm;

void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
uint32_t rd32(const MmWindow &w, uint32_t off) { return *reinterpret_cast<volatile uint32_t *>(w.va + off); }
void wr32(const MmWindow &w, uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(w.va + off) = val;
    barrier();
}

bool mapWindow(MmWindow &w, uint64_t base, uint64_t size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(base, size);
    w.map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}

void unmapWindow(MmWindow &w) {
    if (w.map) w.map->release();
    w = {};
}

bool ensureResourcesLocked() {
    if (gMm.initialized) return true;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    MmWindow dbw = {};
    bool ok = db && mapWindow(dbw, kCmdDbBase, kCmdDbSize) &&
              (gMm.rsc.va || mapWindow(gMm.rsc, kRscBase, kRscSize));
    if (ok) {
        for (uint32_t i = 0; i < kCmdDbSize; i += 4u) {
            const uint32_t word = rd32(dbw, i);
            memcpy(db + i, &word, sizeof(word));
        }
        gMm.layout = qcom_rsc_layout(rd32(gMm.rsc, 0u));
        QcomRpmhResource mmcx = {}, mxc = {}, mm1 = {};
        uint32_t mmcxLvl = 0u, mxcLvl = 0u;
        const bool haveMmcx = !qcom_cmd_db_find(db, kCmdDbSize, "mmcx.lvl", &mmcx) &&
                              !qcom_rpmh_level_index(&mmcx, kLevelNominal, &mmcxLvl);
        const bool haveMxc = !qcom_cmd_db_find(db, kCmdDbSize, "mxc.lvl", &mxc) &&
                             !qcom_rpmh_level_index(&mxc, kLevelNominal, &mxcLvl);
        const bool haveMm1 = !qcom_cmd_db_find(db, kCmdDbSize, "MM1", &mm1);
        ok = haveMmcx && haveMxc && haveMm1;
        if (ok) {
            gMm.mmcxAddr = mmcx.address;
            gMm.mmcxNom = mmcxLvl;
            gMm.mxcAddr = mxc.address;
            gMm.mxcNom = mxcLvl;
            gMm.mm1Addr = mm1.address;
            gMm.initialized = true;
        }
    }
    unmapWindow(dbw);
    if (db) IOFreeData(db, kCmdDbSize);
    return ok;
}

bool sendActiveOneLocked(uint32_t address, uint32_t value) {
    if (!gMm.rsc.va) return false;
    // Keep TCS 2 IRQ enable masked (consistent with CpuFreqProbe/QcomSdx70Mpss) and poll completion.
    wr32(gMm.rsc, kRscTcsOffset, rd32(gMm.rsc, kRscTcsOffset) & ~(1u << kOwnedTcs));
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gMm.layout, kOwnedTcs, &address, &value, 1u, writes, 16u);
    if (!n) return false;
    for (unsigned i = 0; i < n; ++i) wr32(gMm.rsc, kRscTcsOffset + writes[i].offset, writes[i].value);
    const uint32_t bit = 1u << kOwnedTcs;
    const uint32_t cmdStatusOff = gMm.layout.tcs_stride * kOwnedTcs + gMm.layout.cmd_data + 4u;
    bool done = false;
    for (unsigned ms = 0; ms < 50u; ++ms) {
        if ((rd32(gMm.rsc, kRscTcsOffset + gMm.layout.irq_status) & bit) != 0u ||
            (rd32(gMm.rsc, kRscTcsOffset + cmdStatusOff) & (1u << 16)) != 0u) {
            done = true;
            break;
        }
        IOSleep(1);
    }
    const unsigned m = qcom_rpmh_finish(&gMm.layout, kOwnedTcs, writes, 16u);
    for (unsigned i = 0; i < m; ++i) wr32(gMm.rsc, kRscTcsOffset + writes[i].offset, writes[i].value);
    return done;
}
} // namespace

extern "C" int fuxi_mm_rail_get(uint32_t client_bit) {
    if (!fuxi_mm_client_bit_valid(client_bit)) return -EINVAL;
    AppsSmmuLock guard;
    if (!guard.ready()) return -EBUSY;
    const int plan = fuxi_mm_rail_plan_get(&gMm.state, client_bit);
    if (plan < 0) return -EINVAL;
    if (plan == 0) return 0;
    const bool ok = ensureResourcesLocked() &&
                    sendActiveOneLocked(gMm.mxcAddr, gMm.mxcNom) &&
                    sendActiveOneLocked(gMm.mmcxAddr, gMm.mmcxNom) &&
                    sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(1u));
    fuxi_mm_rail_commit_get(&gMm.state, client_bit, ok ? 1 : 0);
    return ok ? 0 : -EIO;
}

extern "C" void fuxi_mm_rail_put(uint32_t client_bit) {
    if (!fuxi_mm_client_bit_valid(client_bit)) return;
    AppsSmmuLock guard;
    if (!guard.ready()) return;
    const int plan = fuxi_mm_rail_plan_put(&gMm.state, client_bit);
    if (plan < 0) return;
    if (plan == 0) {
        // If Camera idle collapse cleared MM1 while VideoProbe still holds rails, keep MM1 asserted.
        if (client_bit == FUXI_MM_CLIENT_CAMERA && gMm.state.clients_mask != 0u && gMm.initialized) {
            (void)sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(1u));
        }
        return;
    }
    bool ok = false;
    if (gMm.initialized) {
        // NEVER send mmcx.lvl=0 or mxc.lvl=0: on SM8550 disp_cc_mdss_core_gdsc (DPU9 + DSI0) is
        // supplied by pm_v6e_s1_level (mmcx.lvl / mxc.lvl), so lowering them collapses the live
        // display. Matches UniXNU-sheng/package/VideoProbe.cpp; only gate off the MM1 bus clock.
        ok = sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(0u));
    }
    fuxi_mm_rail_commit_put(&gMm.state, client_bit, ok ? 1 : 0);
}

extern "C" uint32_t fuxi_mm_rail_active_mask(void) {
    return __atomic_load_n(&gMm.state.active_mask, __ATOMIC_ACQUIRE);
}

extern "C" uint32_t fuxi_mm_rail_clients_mask(void) {
    return __atomic_load_n(&gMm.state.clients_mask, __ATOMIC_ACQUIRE);
}
