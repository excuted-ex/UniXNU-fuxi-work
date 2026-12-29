/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared refcounted SM8550 MMCX/MXC/MM1 RPMh rail controller for VideoProbe (QcomIris) and FuxiCamera.
 * Raises mxc.lvl=NOM, mmcx.lvl=NOM, MM1=1 on 0 -> 1 client transition. On 1 -> 0 client transition,
 * ONLY gates off MM1=0 and NEVER lowers mmcx.lvl or mxc.lvl because on SM8550
 * disp_cc_mdss_core_gdsc (DPU9 + DSI0) is supplied by pm_v6e_s1_level (mmcx.lvl / mxc.lvl).
 * Matches UniXNU-sheng/package/VideoProbe.cpp ("the votes are never lowered").
 * The rails go through TCS 2 under AppsSmmuLock. MM1 and the bandwidth votes go through FuxiIcc.h: the paths below pass managers
 * MM0, MM1, SH1, SH0, MC0, ACV and CN0. With the framework off MM1 is written here. */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <sys/errno.h>
#include <string.h>
#include "AppsSmmuLock.h"
#include "FuxiIcc.h"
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

// The bandwidth clients. Paths and tables: kalama-camera.dtsi cam-cpas (cam_ahb, cam_hf_0, cam_sf_0, cam_sf_icp), kalama.dtsi
// cam_cc_titan_top_gdsc (mmnoc) and qcom,vidc (venus-cnoc, venus-ddr, venus-llcc); the DTB of OS2.0.203.0.VMCCNXM has the same.
struct BandwidthClient {
    char name[12];
    uint32_t rail;
    uint16_t src, dst;
    uint32_t avg, peak;     // kB/s, voted when the rail client arrives
};
enum { kCamHf, kCamSf, kCamIcp, kCamAhb, kCamGdsc, kVidcCnoc, kVidcDdr, kVidcLlcc, kBandwidthClients };
constexpr uint32_t kVideoMinKbps = 1000, kVideoMaxKbps = 15000000;   // qcom,bus-range-kbps
const BandwidthClient bandwidthClients[kBandwidthClients] __attribute__((section("__DATA_CONST,__const"))) = {
    // Until the camera driver passes its own numbers: the largest request of the stock camera captures (IMX800 4K video), the ISP's
    // first request and the sum of the ICP's paths over a 33.3 ms frame.
    {"cam-hf", FUXI_MM_CLIENT_CAMERA, FUXI_ICC_MASTER_CAMNOC_HF, FUXI_ICC_SLAVE_EBI1, 44182900, 44182900},
    {"cam-sf", FUXI_MM_CLIENT_CAMERA, FUXI_ICC_MASTER_CAMNOC_SF, FUXI_ICC_SLAVE_EBI1, 1721000, 0},
    {"cam-icp", FUXI_MM_CLIENT_CAMERA, FUXI_ICC_MASTER_CAMNOC_ICP, FUXI_ICC_SLAVE_EBI1, 2097, 0},
    // cam-ahb-bw-KBps at CAM_LOWSVS_VOTE, the level IFE, SFE and CSID start with (cam_vfe_soc.c, cam_sfe_soc.c, cam_ife_csid_soc.c).
    {"cam-ahb", FUXI_MM_CLIENT_CAMERA, FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_CAMERA_CFG, 0, 76800},
    {"cam-gdsc", FUXI_MM_CLIENT_CAMERA, FUXI_ICC_MASTER_CAMNOC_HF, FUXI_ICC_SLAVE_MNOC_HF_MEM_NOC, 1, 1},   // gdsc-regulator.c
    // msm-vidc: the register path at the top of its range <1000 1000>; DDR and LLCC at the top of theirs <1000 15000000>, the turbo
    // mode a session starts in (msm_vidc_power.c msm_vidc_scale_buses, venus_hfi.c __vote_buses). ib is always 0.
    {"vidc-cnoc", FUXI_MM_CLIENT_VIDEO, FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_VENUS_CFG, 1000, 0},
    {"vidc-ddr", FUXI_MM_CLIENT_VIDEO, FUXI_ICC_MASTER_LLCC, FUXI_ICC_SLAVE_EBI1, kVideoMaxKbps, 0},
    {"vidc-llcc", FUXI_MM_CLIENT_VIDEO, FUXI_ICC_MASTER_VIDEO, FUXI_ICC_SLAVE_LLCC, kVideoMaxKbps, 0},
};
struct fuxi_icc_path *gBandwidth[kBandwidthClients];
uint32_t gBandwidthHeld;      // rail clients whose votes are in
bool gBandwidthOn;            // the paths exist
IOLock *gBandwidthLock;       // orders a rail client's votes with its arrival and departure

struct BandwidthGuard {
    IOLock *lock = __atomic_load_n(&gBandwidthLock, __ATOMIC_ACQUIRE);
    BandwidthGuard() {
        if (!lock) {
            IOLock *mine = IOLockAlloc();
            if (!mine) return;
            if (__atomic_compare_exchange_n(&gBandwidthLock, &lock, mine, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) lock = mine;
            else IOLockFree(mine);
        }
        IOLockLock(lock);
    }
    ~BandwidthGuard() {if (lock) IOLockUnlock(lock);}
};

bool bandwidthReady() {
    if (gBandwidthOn || !&fuxi_icc_get) return gBandwidthOn;
    for (unsigned i = 0; i < kBandwidthClients; ++i) {
        const BandwidthClient &c = bandwidthClients[i];
        gBandwidth[i] = fuxi_icc_get(c.name, c.src, c.dst, 0);
        if (gBandwidth[i]) continue;
        while (i--) {fuxi_icc_put(gBandwidth[i]); gBandwidth[i] = nullptr;}
        return false;
    }
    return gBandwidthOn = true;
}

int voteBandwidth(uint32_t rail, bool on) {
    int error = 0;
    for (unsigned i = 0; i < kBandwidthClients; ++i) {
        const BandwidthClient &c = bandwidthClients[i];
        if (c.rail != rail) continue;
        const int e = fuxi_icc_set_bw(gBandwidth[i], on ? c.avg : 0, on ? c.peak : 0);
        if (e && !error) error = e;
    }
    if (on && !error) gBandwidthHeld |= rail; else gBandwidthHeld &= ~rail;
    return error;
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

static int railsOn(uint32_t client_bit, bool writeMm1) {
    AppsSmmuLock guard;
    if (!guard.ready()) return -EBUSY;
    const int plan = fuxi_mm_rail_plan_get(&gMm.state, client_bit);
    if (plan < 0) return -EINVAL;
    if (plan == 0) return 0;
    const bool ok = ensureResourcesLocked() &&
                    sendActiveOneLocked(gMm.mxcAddr, gMm.mxcNom) &&
                    sendActiveOneLocked(gMm.mmcxAddr, gMm.mmcxNom) &&
                    (!writeMm1 || sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(1u)));
    fuxi_mm_rail_commit_get(&gMm.state, client_bit, ok ? 1 : 0);
    return ok ? 0 : -EIO;
}

static void railsOff(uint32_t client_bit, bool writeMm1) {
    AppsSmmuLock guard;
    if (!guard.ready()) return;
    const int plan = fuxi_mm_rail_plan_put(&gMm.state, client_bit);
    if (plan < 0) return;
    if (plan == 0) {
        // If Camera idle collapse cleared MM1 while VideoProbe still holds rails, keep MM1 asserted.
        if (writeMm1 && client_bit == FUXI_MM_CLIENT_CAMERA && gMm.state.clients_mask != 0u && gMm.initialized) {
            (void)sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(1u));
        }
        return;
    }
    bool ok = false;
    if (gMm.initialized) {
        // NEVER send mmcx.lvl=0 or mxc.lvl=0: on SM8550 disp_cc_mdss_core_gdsc (DPU9 + DSI0) is
        // supplied by pm_v6e_s1_level (mmcx.lvl / mxc.lvl), so lowering them collapses the live
        // display. Matches UniXNU-sheng/package/VideoProbe.cpp; only gate off the MM1 bus clock.
        ok = !writeMm1 || sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(0u));
    }
    fuxi_mm_rail_commit_put(&gMm.state, client_bit, ok ? 1 : 0);
}

extern "C" int fuxi_mm_rail_get(uint32_t client_bit) {
    if (!fuxi_mm_client_bit_valid(client_bit)) return -EINVAL;
    BandwidthGuard guard;
    if (!guard.lock) return -ENOMEM;
    const bool icc = bandwidthReady(), held = fuxi_mm_rail_clients_mask() & client_bit;
    if (const int error = railsOn(client_bit, !icc)) return error;
    if (!icc || gBandwidthHeld & client_bit) return 0;
    const int error = voteBandwidth(client_bit, true);
    if (error) {
        (void)voteBandwidth(client_bit, false);
        if (!held) railsOff(client_bit, false);
    }
    return error;
}

extern "C" void fuxi_mm_rail_put(uint32_t client_bit) {
    if (!fuxi_mm_client_bit_valid(client_bit)) return;
    BandwidthGuard guard;
    if (!guard.lock) return;
    if (gBandwidthHeld & client_bit) (void)voteBandwidth(client_bit, false);
    railsOff(client_bit, !gBandwidthOn);
}

// cam_cpas_hw.c cam_cpas_axi_consolidate_path_votes and cam_cpas_util_vote_hlos_bus_client_bw: a port without bandwidth asks for
// CAM_CPAS_DEFAULT_AXI_BW while a camera streams, anything but zero for at least CAM_CPAS_AXI_MIN_MNOC_AB_BW and _IB_BW (2048 x
// 1024 bytes/s), and only cam_hf_0 has ib-bw-voting-needed. Bps_to_icc divides by 1000 (cam_soc_icc.c).
extern "C" int fuxi_camera_set_bw(uint32_t port, uint64_t ab_bytes_per_s, uint64_t ib_bytes_per_s) {
    if (port > FUXI_CAMERA_PORT_ICP) return -EINVAL;
    constexpr uint64_t kFloor = 2048 * 1024, kTop = 0xffffffffull * 1000;
    uint64_t ab = ab_bytes_per_s < kFloor ? kFloor : ab_bytes_per_s, ib = port == FUXI_CAMERA_PORT_HF ? ib_bytes_per_s : 0;
    if (ib && ib < kFloor) ib = kFloor;
    if (ab > kTop) ab = kTop;
    if (ib > kTop) ib = kTop;
    BandwidthGuard guard;
    if (!guard.lock || !(gBandwidthHeld & FUXI_MM_CLIENT_CAMERA)) return -ENODEV;
    return fuxi_icc_set_bw(gBandwidth[kCamHf + port], (uint32_t)(ab / 1000), (uint32_t)(ib / 1000));
}

// venus_hfi.c __vote_buses: clamped to the range of the bus, as average.
extern "C" int fuxi_video_set_bw(uint32_t ddr_kbps, uint32_t llcc_kbps) {
    auto clamp = [](uint32_t v) {return v < kVideoMinKbps ? kVideoMinKbps : v > kVideoMaxKbps ? kVideoMaxKbps : v;};
    BandwidthGuard guard;
    if (!guard.lock || !(gBandwidthHeld & FUXI_MM_CLIENT_VIDEO)) return -ENODEV;
    const int error = fuxi_icc_set_bw(gBandwidth[kVidcDdr], clamp(ddr_kbps), 0);
    return error ? error : fuxi_icc_set_bw(gBandwidth[kVidcLlcc], clamp(llcc_kbps), 0);
}

extern "C" uint32_t fuxi_mm_rail_active_mask(void) {
    return __atomic_load_n(&gMm.state.active_mask, __ATOMIC_ACQUIRE);
}

extern "C" uint32_t fuxi_mm_rail_clients_mask(void) {
    return __atomic_load_n(&gMm.state.clients_mask, __ATOMIC_ACQUIRE);
}
