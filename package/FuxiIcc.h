/* SPDX-License-Identifier: GPL-2.0-only */
/* Bandwidth votes on the SM8550 buses: a port of the interconnect framework the stock kernel uses (MiCode
 * Xiaomi_Kernel_OpenSource, branch fuxi-t-oss: drivers/interconnect/core.c, drivers/interconnect/qcom/icc-rpmh.c, bcm-voter.c and
 * kalama.c, drivers/soc/qcom/rpmh.c and rpmh-rsc.c). FuxiIcc.cpp has the rules.
 *
 * A client asks for a path between two nodes and then sets the average and peak bandwidth it needs, in kB/s. Each node on the path
 * adds up the averages and takes the highest peak of all clients, and every bus clock manager (SH0 for the LLCC, MC0 for the DDR,
 * ACV, MM0, MM1, CN0, SN2 and so on) gets one vote made from its nodes.
 *
 * Except for fuxi_icc_flush_sleep_sets every function may sleep: call from a thread, without sm8550_apps_smmu_lock held. The functions
 * are weak imports: check &fuxi_icc_get before the first use. The kernel part that always has them defines FUXI_ICC_API empty. */
#ifndef FUXI_ICC_H
#define FUXI_ICC_H
#include <stddef.h>
#include <stdint.h>
#ifndef FUXI_ICC_API
#define FUXI_ICC_API __attribute__((weak_import))
#endif
#ifdef __cplusplus
extern "C" {
#endif

/* Node ids of include/dt-bindings/interconnect/qcom,kalama.h that have clients here; FuxiIccKalama.h has the whole set. */
enum {
    FUXI_ICC_MASTER_APPSS_PROC = 2, FUXI_ICC_MASTER_LLCC = 3, FUXI_ICC_MASTER_QUP_1 = 7, FUXI_ICC_MASTER_QUP_2 = 8,
    FUXI_ICC_MASTER_CAMNOC_HF = 11, FUXI_ICC_MASTER_CAMNOC_ICP = 12, FUXI_ICC_MASTER_CAMNOC_SF = 13, FUXI_ICC_MASTER_MDP = 20,
    FUXI_ICC_MASTER_ANOC_PCIE_GEM_NOC = 25, FUXI_ICC_MASTER_VIDEO = 29, FUXI_ICC_MASTER_QUP_CORE_1 = 37,
    FUXI_ICC_MASTER_QUP_CORE_2 = 38, FUXI_ICC_MASTER_PCIE_0 = 45, FUXI_ICC_MASTER_UFS_MEM = 51, FUXI_ICC_MASTER_USB3_0 = 52,
    FUXI_ICC_SLAVE_EBI1 = 512, FUXI_ICC_SLAVE_CAMERA_CFG = 517, FUXI_ICC_SLAVE_DISPLAY_CFG = 526, FUXI_ICC_SLAVE_IPA_CFG = 530,
    FUXI_ICC_SLAVE_QUP_1 = 541, FUXI_ICC_SLAVE_QUP_2 = 542, FUXI_ICC_SLAVE_UFS_MEM_CFG = 549, FUXI_ICC_SLAVE_USB3_0 = 550,
    FUXI_ICC_SLAVE_VENUS_CFG = 551, FUXI_ICC_SLAVE_LLCC = 558, FUXI_ICC_SLAVE_MNOC_HF_MEM_NOC = 562,
    FUXI_ICC_SLAVE_ANOC_PCIE_GEM_NOC = 566, FUXI_ICC_SLAVE_QUP_CORE_1 = 574, FUXI_ICC_SLAVE_QUP_CORE_2 = 575,
};

/* include/dt-bindings/interconnect/qcom,icc.h: the sets a request counts for. 0 stands for ALWAYS. */
enum {
    FUXI_ICC_TAG_ACTIVE_ONLY = 0x3,   /* the active and the wake set */
    FUXI_ICC_TAG_ALWAYS = 0x7,        /* and the sleep set */
    FUXI_ICC_TAG_PERF_MODE = 0x8,
};

struct fuxi_icc_path;

/* The path from src to dst for client (15 characters are kept for the diagnostics). NULL when the framework is off (boot-arg
 * fuxi-icc=0), a node is unknown or no path exists. The path asks for nothing until its first fuxi_icc_set_bw. */
struct fuxi_icc_path *fuxi_icc_get(const char *client, uint16_t src, uint16_t dst, uint32_t tag) FUXI_ICC_API;
/* Asks for avg_kbps and peak_kbps on the path and returns once the hardware took the new votes. 0, or a negative errno with the
 * request back at its previous value. A NULL path is accepted and does nothing. */
int fuxi_icc_set_bw(struct fuxi_icc_path *path, uint32_t avg_kbps, uint32_t peak_kbps) FUXI_ICC_API;
/* Leaves the path out of the sums, or takes it back in with the bandwidth it had. */
int fuxi_icc_enable(struct fuxi_icc_path *path, int enable) FUXI_ICC_API;
/* Drops the request and frees the path. */
void fuxi_icc_put(struct fuxi_icc_path *path) FUXI_ICC_API;

/* Sets up the framework, the clients of the drivers that keep one vote while they run (FuxiIcc.cpp fixedClients) and ends the
 * boot phase. */
void fuxi_icc_start(void) FUXI_ICC_API;
/* Sends the votes of managers whose last transfer failed again. */
void fuxi_icc_retry(void) FUXI_ICC_API;

/* Writes the sleep and wake votes into the sleep and wake TCSs of the RSC, for the last CPU before it powers the cluster down, with
 * interrupts off and no transfer running (rpmh-rsc.c rpmh_rsc_pd_cb). -EBUSY when a transfer is running; the caller then does not
 * power down. */
int fuxi_icc_flush_sleep_sets(void) FUXI_ICC_API;

/* A manager's command DB entry and its current votes; index 0 active, 1 wake, 2 sleep. */
struct fuxi_icc_bcm_votes {
    uint32_t address, unit;
    uint16_t width;
    uint8_t vcd;
    uint16_t x[3], y[3];
};
int fuxi_icc_bcm(const char *name, struct fuxi_icc_bcm_votes *out) FUXI_ICC_API;
/* All clients with their requests and all managers with their votes, as text. Returns the size including the NUL. */
size_t fuxi_icc_text(char *out, size_t capacity) FUXI_ICC_API;

#ifdef __cplusplus
}
#endif
#endif
