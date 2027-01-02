/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared refcounted SM8550 MMCX/MXC/MM1 RPMh rail controller for VideoProbe (QcomIris) and FuxiCamera.
 * Raises mxc.lvl=NOM, mmcx.lvl=NOM, MM1=1 on 0 -> 1 client transition. On 1 -> 0 client transition,
 * gates off MM1=0 and lowers mmcx.lvl and mxc.lvl to what the display needs, never to 0: on SM8550
 * disp_cc_mdss_core_gdsc (DPU9 + DSI0) is supplied by mmcx.lvl. The camera's probe takes the rails at every
 * boot, so without this the display ran at NOM all day. The level follows from the MDP clock that DISP_CC
 * runs, which the boot loader sets and nothing here changes; it is read once, at the first release.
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
constexpr uint64_t kDispCcBase = 0xaf00000ull;
constexpr uint64_t kDispCcSize = 0x9000ull;
constexpr uint32_t kDispCcPll0 = 0x0u, kDispCcMdpRcg = 0x80d8u; // dispcc-sm8550.c; L at +0x10, ALPHA at +0x14 of a Lucid OLE PLL

struct MmWindow {
    IOMemoryMap *map;
    volatile uint8_t *va;
};

struct MmRailsCtx {
    MmWindow rsc;
    QcomRscLayout layout;
    uint32_t mmcxAddr;
    uint32_t mxcAddr;
    QcomRpmhResource mmcx, mxc;
    FuxiMmDispClock disp;
    uint32_t dispLevel;             // 0 until DISP_CC was read
    uint32_t testLevel;             // 0 = automatic
    uint32_t mmcxLevel, mxcLevel;   // last votes sent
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
        uint32_t index = 0u;
        const bool haveMmcx = !qcom_cmd_db_find(db, kCmdDbSize, "mmcx.lvl", &mmcx) &&
                              !qcom_rpmh_level_index(&mmcx, FUXI_MM_LEVEL_NOM, &index);
        const bool haveMxc = !qcom_cmd_db_find(db, kCmdDbSize, "mxc.lvl", &mxc) &&
                             !qcom_rpmh_level_index(&mxc, FUXI_MM_LEVEL_NOM, &index);
        const bool haveMm1 = !qcom_cmd_db_find(db, kCmdDbSize, "MM1", &mm1);
        ok = haveMmcx && haveMxc && haveMm1;
        if (ok) {
            gMm.mmcxAddr = mmcx.address;
            gMm.mmcx = mmcx;
            gMm.mxcAddr = mxc.address;
            gMm.mxc = mxc;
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

uint32_t displayLevelLocked() {
    if (gMm.dispLevel) return gMm.dispLevel;
    MmWindow cc = {};
    if (!mapWindow(cc, kDispCcBase, kDispCcSize)) {
        unmapWindow(cc);
        return FUXI_MM_LEVEL_NOM;
    }
    gMm.disp.cmd = rd32(cc, kDispCcMdpRcg);
    gMm.disp.cfg = rd32(cc, kDispCcMdpRcg + 4u);
    gMm.disp.pll_l = rd32(cc, kDispCcPll0 + 0x10u);
    gMm.disp.pll_alpha = rd32(cc, kDispCcPll0 + 0x14u);
    unmapWindow(cc);
    gMm.dispLevel = fuxi_mm_display_level(&gMm.disp);
    IOLog("[fuxi-mm-rails] mdp %u kHz (cfg %#x), pll %u kHz: display level %u\n", fuxi_mm_disp_mdp_khz(&gMm.disp), gMm.disp.cfg,
          fuxi_mm_disp_pll_khz(&gMm.disp), gMm.dispLevel);
    return gMm.dispLevel;
}

// MMCX at level and MXC at the level that goes with it. Raises MXC before MMCX and lowers it after.
bool sendLevelLocked(uint32_t level) {
    const uint32_t mxcLevel = fuxi_mm_mxc_level(level);
    uint32_t mmcxIndex = 0u, mxcIndex = 0u;
    if (qcom_rpmh_level_index(&gMm.mmcx, level, &mmcxIndex) || qcom_rpmh_level_index(&gMm.mxc, mxcLevel, &mxcIndex)) return false;
    const bool lower = gMm.mmcxLevel != 0u && level < gMm.mmcxLevel;
    bool ok = lower ? sendActiveOneLocked(gMm.mmcxAddr, mmcxIndex) : sendActiveOneLocked(gMm.mxcAddr, mxcIndex);
    ok = ok && (lower ? sendActiveOneLocked(gMm.mxcAddr, mxcIndex) : sendActiveOneLocked(gMm.mmcxAddr, mmcxIndex));
    if (ok) {
        gMm.mmcxLevel = level;
        gMm.mxcLevel = mxcLevel;
    }
    return ok;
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
                    sendLevelLocked(gMm.testLevel ? gMm.testLevel : (uint32_t)FUXI_MM_LEVEL_NOM) &&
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
        // The camera's probe votes NOM on its own as well, so what is sent here is always a lowering from NOM.
        gMm.mmcxLevel = FUXI_MM_LEVEL_NOM;
        ok = sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(0u)) &&
             sendLevelLocked(gMm.testLevel ? gMm.testLevel : displayLevelLocked());
    }
    fuxi_mm_rail_commit_put(&gMm.state, client_bit, ok ? 1 : 0);
}

extern "C" uint32_t fuxi_mm_rail_active_mask(void) {
    return __atomic_load_n(&gMm.state.active_mask, __ATOMIC_ACQUIRE);
}

extern "C" uint32_t fuxi_mm_rail_clients_mask(void) {
    return __atomic_load_n(&gMm.state.clients_mask, __ATOMIC_ACQUIRE);
}

extern "C" int fuxi_mm_rail_set_level(uint32_t level) {
    AppsSmmuLock guard;
    if (!guard.ready()) return EBUSY;
    if (!gMm.initialized || !gMm.dispLevel) return ENXIO; // before the first release
    if (level && !fuxi_mm_test_level_valid(level, gMm.dispLevel)) return EINVAL;
    gMm.testLevel = level;
    if (!level) level = gMm.state.clients_mask ? (uint32_t)FUXI_MM_LEVEL_NOM : gMm.dispLevel;
    return sendLevelLocked(level) ? 0 : EIO;
}

extern "C" void fuxi_mm_rail_describe(char *text, unsigned size) {
    snprintf(text, size, "mmcx=%u mxc=%u display=%u mdp_khz=%u pll_khz=%u cfg=%#x clients=%#x test=%u on=%u off=%u err=%u",
             gMm.mmcxLevel, gMm.mxcLevel, gMm.dispLevel, fuxi_mm_disp_mdp_khz(&gMm.disp), fuxi_mm_disp_pll_khz(&gMm.disp), gMm.disp.cfg,
             gMm.state.clients_mask, gMm.testLevel, gMm.state.on_count, gMm.state.off_count, gMm.state.errors);
}

// FuxiCamera's bandwidth requests go through an interconnect framework, which this board package does not have. -ENODEV is the
// answer for that: the driver then votes for its own paths, as it did before. The kernel link needs the symbol.
extern "C" int fuxi_camera_set_bw(uint32_t port, uint64_t ab_bytes_per_s, uint64_t ib_bytes_per_s) {
    (void)port; (void)ab_bytes_per_s; (void)ib_bytes_per_s;
    return -19;
}

/* The modem driver asks for these through weak imports, which the kernel linker does not accept. There is no interconnect
 * framework here: no path, and the driver writes the bus clock managers itself, as before. */
struct fuxi_icc_path;
extern "C" struct fuxi_icc_path *fuxi_icc_get(const char *, uint16_t, uint16_t, uint32_t) { return nullptr; }
extern "C" int fuxi_icc_set_bw(struct fuxi_icc_path *, uint32_t, uint32_t) { return -19; }
