/* SPDX-License-Identifier: GPL-2.0-only */
/* The SM8550 (kalama) network-on-chip topology and its bus clock managers for the application processor's voter.
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022, Qualcomm Innovation Center, Inc. All rights reserved.
 * Generated from MiCode Xiaomi_Kernel_OpenSource, branch fuxi-t-oss, drivers/interconnect/qcom/kalama.c (struct qcom_icc_node,
 * qcom_icc_bcm and qcom_icc_desc) and include/dt-bindings/interconnect/qcom,kalama.h: every node and manager of the "hlos" voter
 * (voter_idx 0). The nodes with ids from 1000 on belong to the display and camera RSCs. */
#ifndef FUXI_ICC_KALAMA_H
#define FUXI_ICC_KALAMA_H
#include <stdint.h>

enum {
    FUXI_ICC_AGGRE1_NOC = 0,
    FUXI_ICC_AGGRE2_NOC = 1,
    FUXI_ICC_CLK_VIRT = 2,
    FUXI_ICC_CNOC_CFG = 3,
    FUXI_ICC_CNOC_MAIN = 4,
    FUXI_ICC_GEM_NOC = 5,
    FUXI_ICC_LPASS_AG_NOC = 6,
    FUXI_ICC_LPASS_LPIAON_NOC = 7,
    FUXI_ICC_LPASS_LPICX_NOC = 8,
    FUXI_ICC_MC_VIRT = 9,
    FUXI_ICC_MMSS_NOC = 10,
    FUXI_ICC_NSP_NOC = 11,
    FUXI_ICC_PCIE_ANOC = 12,
    FUXI_ICC_SYSTEM_NOC = 13,
};

/* id, provider, channels, bus width in bytes, first link and number of links in fuxi_icc_links. */
struct fuxi_icc_node { uint16_t id; uint8_t provider, channels, buswidth, first_link, num_links; };
enum { FUXI_ICC_NODES = 125, FUXI_ICC_BCMS = 19 };
static const struct fuxi_icc_node fuxi_icc_nodes[FUXI_ICC_NODES] FUXI_ICC_RO_CONST = {
    { 0, FUXI_ICC_GEM_NOC, 1, 8, 0, 2 }, /* alm_gpu_tcu, MASTER_GPU_TCU */
    { 1, FUXI_ICC_GEM_NOC, 1, 8, 2, 2 }, /* alm_sys_tcu, MASTER_SYS_TCU */
    { 2, FUXI_ICC_GEM_NOC, 3, 32, 4, 3 }, /* chm_apps, MASTER_APPSS_PROC */
    { 3, FUXI_ICC_MC_VIRT, 4, 4, 7, 1 }, /* llcc_mc, MASTER_LLCC */
    { 4, FUXI_ICC_SYSTEM_NOC, 1, 4, 8, 1 }, /* qhm_gic, MASTER_GIC_AHB */
    { 5, FUXI_ICC_AGGRE2_NOC, 1, 4, 9, 1 }, /* qhm_qdss_bam, MASTER_QDSS_BAM */
    { 6, FUXI_ICC_AGGRE1_NOC, 1, 4, 10, 1 }, /* qhm_qspi, MASTER_QSPI_0 */
    { 7, FUXI_ICC_AGGRE1_NOC, 1, 4, 11, 1 }, /* qhm_qup1, MASTER_QUP_1 */
    { 8, FUXI_ICC_AGGRE2_NOC, 1, 4, 12, 1 }, /* qhm_qup2, MASTER_QUP_2 */
    { 9, FUXI_ICC_SYSTEM_NOC, 1, 16, 13, 1 }, /* qnm_aggre1_noc, MASTER_A1NOC_SNOC */
    { 10, FUXI_ICC_SYSTEM_NOC, 1, 16, 14, 1 }, /* qnm_aggre2_noc, MASTER_A2NOC_SNOC */
    { 11, FUXI_ICC_MMSS_NOC, 2, 32, 15, 1 }, /* qnm_camnoc_hf, MASTER_CAMNOC_HF */
    { 12, FUXI_ICC_MMSS_NOC, 1, 8, 16, 1 }, /* qnm_camnoc_icp, MASTER_CAMNOC_ICP */
    { 13, FUXI_ICC_MMSS_NOC, 2, 32, 17, 1 }, /* qnm_camnoc_sf, MASTER_CAMNOC_SF */
    { 14, FUXI_ICC_CNOC_MAIN, 1, 16, 18, 6 }, /* qnm_gemnoc_cnoc, MASTER_GEM_NOC_CNOC */
    { 15, FUXI_ICC_CNOC_MAIN, 1, 8, 24, 2 }, /* qnm_gemnoc_pcie, MASTER_GEM_NOC_PCIE_SNOC */
    { 16, FUXI_ICC_GEM_NOC, 2, 32, 26, 2 }, /* qnm_gpu, MASTER_GFX3D */
    { 17, FUXI_ICC_GEM_NOC, 1, 16, 28, 3 }, /* qnm_lpass_gemnoc, MASTER_LPASS_GEM_NOC */
    { 18, FUXI_ICC_LPASS_LPIAON_NOC, 1, 16, 31, 1 }, /* qnm_lpass_lpinoc, MASTER_LPASS_LPINOC */
    { 19, FUXI_ICC_LPASS_AG_NOC, 1, 16, 32, 1 }, /* qnm_lpiaon_noc, MASTER_LPIAON_NOC */
    { 20, FUXI_ICC_MMSS_NOC, 2, 32, 33, 1 }, /* qnm_mdp, MASTER_MDP */
    { 21, FUXI_ICC_GEM_NOC, 1, 16, 34, 3 }, /* qnm_mdsp, MASTER_MSS_PROC */
    { 22, FUXI_ICC_GEM_NOC, 2, 32, 37, 2 }, /* qnm_mnoc_hf, MASTER_MNOC_HF_MEM_NOC */
    { 23, FUXI_ICC_GEM_NOC, 2, 32, 39, 2 }, /* qnm_mnoc_sf, MASTER_MNOC_SF_MEM_NOC */
    { 24, FUXI_ICC_GEM_NOC, 2, 32, 41, 2 }, /* qnm_nsp_gemnoc, MASTER_COMPUTE_NOC */
    { 25, FUXI_ICC_GEM_NOC, 1, 16, 43, 2 }, /* qnm_pcie, MASTER_ANOC_PCIE_GEM_NOC */
    { 26, FUXI_ICC_GEM_NOC, 1, 8, 45, 1 }, /* qnm_snoc_gc, MASTER_SNOC_GC_MEM_NOC */
    { 27, FUXI_ICC_GEM_NOC, 1, 16, 46, 3 }, /* qnm_snoc_sf, MASTER_SNOC_SF_MEM_NOC */
    { 28, FUXI_ICC_MMSS_NOC, 1, 32, 49, 1 }, /* qnm_vapss_hcp, MASTER_CDSP_HCP */
    { 29, FUXI_ICC_MMSS_NOC, 2, 32, 50, 1 }, /* qnm_video, MASTER_VIDEO */
    { 30, FUXI_ICC_MMSS_NOC, 1, 8, 51, 1 }, /* qnm_video_cv_cpu, MASTER_VIDEO_CV_PROC */
    { 31, FUXI_ICC_MMSS_NOC, 1, 32, 52, 1 }, /* qnm_video_cvp, MASTER_VIDEO_PROC */
    { 32, FUXI_ICC_MMSS_NOC, 1, 8, 53, 1 }, /* qnm_video_v_cpu, MASTER_VIDEO_V_PROC */
    { 33, FUXI_ICC_CNOC_CFG, 1, 4, 54, 44 }, /* qsm_cfg, MASTER_CNOC_CFG */
    { 34, FUXI_ICC_MMSS_NOC, 1, 4, 98, 1 }, /* qsm_mnoc_cfg, MASTER_CNOC_MNOC_CFG */
    { 35, FUXI_ICC_PCIE_ANOC, 1, 4, 99, 1 }, /* qsm_pcie_anoc_cfg, MASTER_PCIE_ANOC_CFG */
    { 36, FUXI_ICC_CLK_VIRT, 1, 4, 100, 1 }, /* qup0_core_master, MASTER_QUP_CORE_0 */
    { 37, FUXI_ICC_CLK_VIRT, 1, 4, 101, 1 }, /* qup1_core_master, MASTER_QUP_CORE_1 */
    { 38, FUXI_ICC_CLK_VIRT, 1, 4, 102, 1 }, /* qup2_core_master, MASTER_QUP_CORE_2 */
    { 39, FUXI_ICC_AGGRE2_NOC, 1, 8, 103, 1 }, /* qxm_crypto, MASTER_CRYPTO */
    { 40, FUXI_ICC_AGGRE2_NOC, 1, 8, 104, 1 }, /* qxm_ipa, MASTER_IPA */
    { 41, FUXI_ICC_LPASS_LPICX_NOC, 1, 16, 105, 1 }, /* qxm_lpinoc_dsp_axim, MASTER_LPASS_PROC */
    { 42, FUXI_ICC_NSP_NOC, 2, 32, 106, 1 }, /* qxm_nsp, MASTER_CDSP_PROC */
    { 43, FUXI_ICC_AGGRE2_NOC, 1, 8, 107, 1 }, /* qxm_sp, MASTER_SP */
    { 44, FUXI_ICC_SYSTEM_NOC, 1, 8, 108, 1 }, /* xm_gic, MASTER_GIC */
    { 45, FUXI_ICC_PCIE_ANOC, 1, 8, 109, 1 }, /* xm_pcie3_0, MASTER_PCIE_0 */
    { 46, FUXI_ICC_PCIE_ANOC, 1, 16, 110, 1 }, /* xm_pcie3_1, MASTER_PCIE_1 */
    { 47, FUXI_ICC_AGGRE2_NOC, 1, 8, 111, 1 }, /* xm_qdss_etr_0, MASTER_QDSS_ETR */
    { 48, FUXI_ICC_AGGRE2_NOC, 1, 8, 112, 1 }, /* xm_qdss_etr_1, MASTER_QDSS_ETR_1 */
    { 49, FUXI_ICC_AGGRE2_NOC, 1, 8, 113, 1 }, /* xm_sdc2, MASTER_SDCC_2 */
    { 50, FUXI_ICC_AGGRE1_NOC, 1, 8, 114, 1 }, /* xm_sdc4, MASTER_SDCC_4 */
    { 51, FUXI_ICC_AGGRE1_NOC, 1, 16, 115, 1 }, /* xm_ufs_mem, MASTER_UFS_MEM */
    { 52, FUXI_ICC_AGGRE1_NOC, 1, 8, 116, 1 }, /* xm_usb3_0, MASTER_USB3_0 */
    { 512, FUXI_ICC_MC_VIRT, 4, 4, 0, 0 }, /* ebi, SLAVE_EBI1 */
    { 513, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_ahb2phy0, SLAVE_AHB2PHY_SOUTH */
    { 514, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_ahb2phy1, SLAVE_AHB2PHY_NORTH */
    { 515, FUXI_ICC_CNOC_MAIN, 1, 4, 0, 0 }, /* qhs_aoss, SLAVE_AOSS */
    { 516, FUXI_ICC_CNOC_CFG, 1, 8, 0, 0 }, /* qhs_apss, SLAVE_APPSS */
    { 517, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_camera_cfg, SLAVE_CAMERA_CFG */
    { 518, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_clk_ctl, SLAVE_CLK_CTL */
    { 519, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_cpr_cx, SLAVE_RBCPR_CX_CFG */
    { 520, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_cpr_mmcx, SLAVE_RBCPR_MMCX_CFG */
    { 521, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_cpr_mxa, SLAVE_RBCPR_MXA_CFG */
    { 522, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_cpr_mxc, SLAVE_RBCPR_MXC_CFG */
    { 523, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_cpr_nspcx, SLAVE_CPR_NSPCX */
    { 524, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_crypto0_cfg, SLAVE_CRYPTO_0_CFG */
    { 525, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_cx_rdpm, SLAVE_CX_RDPM */
    { 526, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_display_cfg, SLAVE_DISPLAY_CFG */
    { 527, FUXI_ICC_CNOC_CFG, 1, 8, 0, 0 }, /* qhs_gpuss_cfg, SLAVE_GFX3D_CFG */
    { 528, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_i2c, SLAVE_I2C */
    { 529, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_imem_cfg, SLAVE_IMEM_CFG */
    { 530, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_ipa, SLAVE_IPA_CFG */
    { 531, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_ipc_router, SLAVE_IPC_ROUTER_CFG */
    { 532, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_mss_cfg, SLAVE_CNOC_MSS */
    { 533, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_mx_rdpm, SLAVE_MX_RDPM */
    { 534, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_pcie0_cfg, SLAVE_PCIE_0_CFG */
    { 535, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_pcie1_cfg, SLAVE_PCIE_1_CFG */
    { 536, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_pdm, SLAVE_PDM */
    { 537, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_pimem_cfg, SLAVE_PIMEM_CFG */
    { 538, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_prng, SLAVE_PRNG */
    { 539, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_qdss_cfg, SLAVE_QDSS_CFG */
    { 540, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_qspi, SLAVE_QSPI_0 */
    { 541, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_qup1, SLAVE_QUP_1 */
    { 542, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_qup2, SLAVE_QUP_2 */
    { 543, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_sdc2, SLAVE_SDCC_2 */
    { 544, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_sdc4, SLAVE_SDCC_4 */
    { 545, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_spss_cfg, SLAVE_SPSS_CFG */
    { 546, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_tcsr, SLAVE_TCSR */
    { 547, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_tlmm, SLAVE_TLMM */
    { 548, FUXI_ICC_CNOC_MAIN, 1, 4, 0, 0 }, /* qhs_tme_cfg, SLAVE_TME_CFG */
    { 549, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_ufs_mem_cfg, SLAVE_UFS_MEM_CFG */
    { 550, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_usb3_0, SLAVE_USB3_0 */
    { 551, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_venus_cfg, SLAVE_VENUS_CFG */
    { 552, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qhs_vsense_ctrl_cfg, SLAVE_VSENSE_CTRL_CFG */
    { 553, FUXI_ICC_AGGRE1_NOC, 1, 16, 117, 1 }, /* qns_a1noc_snoc, SLAVE_A1NOC_SNOC */
    { 554, FUXI_ICC_AGGRE2_NOC, 1, 16, 118, 1 }, /* qns_a2noc_snoc, SLAVE_A2NOC_SNOC */
    { 555, FUXI_ICC_GEM_NOC, 1, 16, 119, 1 }, /* qns_gem_noc_cnoc, SLAVE_GEM_NOC_CNOC */
    { 556, FUXI_ICC_SYSTEM_NOC, 1, 8, 120, 1 }, /* qns_gemnoc_gc, SLAVE_SNOC_GEM_NOC_GC */
    { 557, FUXI_ICC_SYSTEM_NOC, 1, 16, 121, 1 }, /* qns_gemnoc_sf, SLAVE_SNOC_GEM_NOC_SF */
    { 558, FUXI_ICC_GEM_NOC, 4, 16, 122, 1 }, /* qns_llcc, SLAVE_LLCC */
    { 559, FUXI_ICC_LPASS_AG_NOC, 1, 16, 123, 1 }, /* qns_lpass_ag_noc_gemnoc, SLAVE_LPASS_GEM_NOC */
    { 560, FUXI_ICC_LPASS_LPIAON_NOC, 1, 16, 124, 1 }, /* qns_lpass_aggnoc, SLAVE_LPIAON_NOC_LPASS_AG_NOC */
    { 561, FUXI_ICC_LPASS_LPICX_NOC, 1, 16, 125, 1 }, /* qns_lpi_aon_noc, SLAVE_LPICX_NOC_LPIAON_NOC */
    { 562, FUXI_ICC_MMSS_NOC, 2, 32, 126, 1 }, /* qns_mem_noc_hf, SLAVE_MNOC_HF_MEM_NOC */
    { 563, FUXI_ICC_MMSS_NOC, 2, 32, 127, 1 }, /* qns_mem_noc_sf, SLAVE_MNOC_SF_MEM_NOC */
    { 564, FUXI_ICC_NSP_NOC, 2, 32, 128, 1 }, /* qns_nsp_gemnoc, SLAVE_CDSP_MEM_NOC */
    { 565, FUXI_ICC_GEM_NOC, 1, 8, 129, 1 }, /* qns_pcie, SLAVE_MEM_NOC_PCIE_SNOC */
    { 566, FUXI_ICC_PCIE_ANOC, 1, 16, 130, 1 }, /* qns_pcie_mem_noc, SLAVE_ANOC_PCIE_GEM_NOC */
    { 567, FUXI_ICC_CNOC_MAIN, 1, 4, 131, 1 }, /* qss_cfg, SLAVE_CNOC_CFG */
    { 568, FUXI_ICC_CNOC_MAIN, 1, 4, 0, 0 }, /* qss_ddrss_cfg, SLAVE_DDRSS_CFG */
    { 569, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qss_lpass_qtb_cfg, SLAVE_LPASS_QTB_CFG */
    { 570, FUXI_ICC_CNOC_CFG, 1, 4, 132, 1 }, /* qss_mnoc_cfg, SLAVE_CNOC_MNOC_CFG */
    { 571, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* qss_nsp_qtb_cfg, SLAVE_NSP_QTB_CFG */
    { 572, FUXI_ICC_CNOC_CFG, 1, 4, 133, 1 }, /* qss_pcie_anoc_cfg, SLAVE_PCIE_ANOC_CFG */
    { 573, FUXI_ICC_CLK_VIRT, 1, 4, 0, 0 }, /* qup0_core_slave, SLAVE_QUP_CORE_0 */
    { 574, FUXI_ICC_CLK_VIRT, 1, 4, 0, 0 }, /* qup1_core_slave, SLAVE_QUP_CORE_1 */
    { 575, FUXI_ICC_CLK_VIRT, 1, 4, 0, 0 }, /* qup2_core_slave, SLAVE_QUP_CORE_2 */
    { 576, FUXI_ICC_CNOC_MAIN, 1, 8, 0, 0 }, /* qxs_boot_imem, SLAVE_BOOT_IMEM */
    { 577, FUXI_ICC_CNOC_MAIN, 1, 8, 0, 0 }, /* qxs_imem, SLAVE_IMEM */
    { 578, FUXI_ICC_MMSS_NOC, 1, 4, 0, 0 }, /* srvc_mnoc, SLAVE_SERVICE_MNOC */
    { 579, FUXI_ICC_PCIE_ANOC, 1, 4, 0, 0 }, /* srvc_pcie_aggre_noc, SLAVE_SERVICE_PCIE_ANOC */
    { 580, FUXI_ICC_CNOC_MAIN, 1, 8, 0, 0 }, /* xs_pcie_0, SLAVE_PCIE_0 */
    { 581, FUXI_ICC_CNOC_MAIN, 1, 16, 0, 0 }, /* xs_pcie_1, SLAVE_PCIE_1 */
    { 582, FUXI_ICC_CNOC_CFG, 1, 4, 0, 0 }, /* xs_qdss_stm, SLAVE_QDSS_STM */
    { 583, FUXI_ICC_CNOC_CFG, 1, 8, 0, 0 }, /* xs_sys_tcu_cfg, SLAVE_TCU */
};
static const uint16_t fuxi_icc_links[] FUXI_ICC_RO_CONST = {
    555, 558, 555, 558, 555, 558, 565, 512, 557, 554, 553, 553, 554, 557, 557, 562,
    563, 563, 515, 548, 567, 568, 576, 577, 580, 581, 555, 558, 555, 558, 565, 560,
    559, 562, 555, 558, 565, 555, 558, 555, 558, 555, 558, 555, 558, 558, 555, 558,
    565, 563, 563, 563, 563, 563, 513, 514, 516, 517, 518, 519, 520, 521, 522, 523,
    524, 525, 526, 527, 528, 529, 530, 531, 532, 533, 534, 535, 536, 537, 538, 539,
    540, 541, 542, 543, 544, 545, 546, 547, 549, 550, 551, 552, 569, 570, 571, 572,
    582, 583, 578, 579, 573, 574, 575, 554, 554, 561, 564, 554, 556, 566, 566, 554,
    554, 554, 553, 553, 553, 9, 10, 14, 26, 27, 3, 17, 19, 18, 22, 23,
    24, 15, 25, 33, 34, 35,
};

/* name, enable_mask, perf_mode_mask, vote_scale, keepalive, keepalive_early, first node and number of nodes in fuxi_icc_bcm_nodes. */
struct fuxi_icc_bcm_desc { char name[5]; uint8_t enable_mask, perf_mode_mask; uint16_t vote_scale; bool keepalive, keepalive_early; uint8_t first_node, num_nodes; };
static const struct fuxi_icc_bcm_desc fuxi_icc_bcms[FUXI_ICC_BCMS] FUXI_ICC_RO_CONST = {
    { "ACV", 0x8, 0x2, 1000, false, false, 0, 1 }, /* ebi */
    { "CE0", 0x0, 0x0, 1000, false, false, 1, 1 }, /* qxm_crypto */
    { "CN0", 0x1, 0x0, 1000, true, false, 2, 51 }, /* 51 nodes */
    { "CN1", 0x0, 0x0, 1000, false, false, 53, 4 }, /* qhs_display_cfg, qhs_i2c, qhs_qup1, qhs_qup2 */
    { "CO0", 0x1, 0x0, 1000, false, false, 57, 2 }, /* qxm_nsp, qns_nsp_gemnoc */
    { "LP0", 0x0, 0x0, 1000, false, false, 59, 2 }, /* qnm_lpass_lpinoc, qns_lpass_aggnoc */
    { "MC0", 0x0, 0x0, 1000, true, false, 61, 1 }, /* ebi */
    { "MM0", 0x0, 0x0, 1000, false, true, 62, 1 }, /* qns_mem_noc_hf */
    { "MM1", 0x1, 0x0, 1000, false, false, 63, 8 }, /* 8 nodes */
    { "QUP0", 0x0, 0x0, 1, true, false, 71, 1 }, /* qup0_core_slave */
    { "QUP1", 0x0, 0x0, 1, true, false, 72, 1 }, /* qup1_core_slave */
    { "QUP2", 0x0, 0x0, 1, true, false, 73, 1 }, /* qup2_core_slave */
    { "SH0", 0x0, 0x0, 1000, true, false, 74, 1 }, /* qns_llcc */
    { "SH1", 0x1, 0x0, 1000, false, false, 75, 13 }, /* 13 nodes */
    { "SN0", 0x0, 0x0, 1000, true, false, 88, 1 }, /* qns_gemnoc_sf */
    { "SN1", 0x1, 0x0, 1000, false, false, 89, 3 }, /* qhm_gic, xm_gic, qns_gemnoc_gc */
    { "SN2", 0x0, 0x0, 1000, false, false, 92, 1 }, /* qnm_aggre1_noc */
    { "SN3", 0x0, 0x0, 1000, false, false, 93, 1 }, /* qnm_aggre2_noc */
    { "SN7", 0x0, 0x0, 1000, false, false, 94, 1 }, /* qns_pcie_mem_noc */
};
/* Indices into fuxi_icc_nodes. */
static const uint8_t fuxi_icc_bcm_nodes[] FUXI_ICC_RO_CONST = {
    53, 39, 33, 54, 55, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 68, 70, 71, 72, 73,
    74, 75, 76, 77, 78, 79, 80, 81, 84, 85, 86, 87, 88, 90, 91, 92, 93, 110, 111, 112,
    113, 123, 124, 14, 15, 56, 89, 108, 109, 117, 118, 121, 122, 67, 69, 82, 83, 42, 105, 18,
    101, 53, 103, 11, 12, 13, 28, 30, 31, 32, 104, 114, 115, 116, 99, 0, 1, 2, 16, 21,
    22, 23, 24, 25, 26, 27, 96, 106, 98, 4, 44, 97, 9, 10, 107,
};
#endif
