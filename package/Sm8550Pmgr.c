/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Layer 2a: Pure-data SM8550 SoC description table for QcomPmgrCore.
 * Reusable across SM8550 boards (no board-specific PMIC VRMs or client names).
 * Verified against Linux v6.12 (gcc/dispcc/gpucc/videocc/tcsrcc-sm8550.c,
 * drivers/interconnect/qcom/sm8550.c, rpmhpd.c) and ianchb/sm8550-mainline PR #11:
 *   - 955f2ea3b9: clear GCC + 0x52024 (GDSC_SLEEP_ENA_VOTE = 0) at init
 *   - 1fe8273c8d: set RETAIN_FF_ENABLE (BIT 11) on powered GCC GDSCs
 *   - 967e011013 / 3a553cf01d: pcie_0 and usb30_prim are PWRSTS_RET_ON
 *   - 459172c821: AOSS QMP releases bootloader cx_mol / ddr_mol holds
 *   - 9de4a46127: SN0 keeps minimal sleep floor (1, 1)
 *   - cd88cg6: dropping DDR BCMs requires mxc.lvl paired drop */
#include "Sm8550Pmgr.h"

static const QcomPmgrDomainDesc kSm8550Domains[SM8550_PMGR_DOM_COUNT] = {
    {SM8550_PMGR_DOM_GCC,      "gcc",      0x00100000ULL, 0x000b0000u, -1,                  0u},
    {SM8550_PMGR_DOM_DISP_CC,  "disp_cc",  0x0af00000ULL, 0x00010000u, SM8550_PMGR_DOM_GCC, 0x27004u},
    {SM8550_PMGR_DOM_GPU_CC,   "gpu_cc",   0x03d90000ULL, 0x0000a000u, SM8550_PMGR_DOM_GCC, 0x71004u},
    {SM8550_PMGR_DOM_VIDEO_CC, "video_cc", 0x0aaf0000ULL, 0x00010000u, SM8550_PMGR_DOM_GCC, 0x32004u},
    {SM8550_PMGR_DOM_TCSR_CC,  "tcsr_cc",  0x01fd5000ULL, 0x00001000u, -1,                  0u},
};

static const QcomPmgrGdscDesc kSm8550Gdscs[SM8550_PMGR_GDSC_COUNT] = {
    {SM8550_PMGR_GDSC_PCIE_0,      "pcie_0",      SM8550_PMGR_DOM_GCC,      0x6b004u, 0u,      0x52020u, (1u << 0),
     QCOM_PMGR_GDSC_F_VOTABLE | QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF | QCOM_PMGR_GDSC_F_RET_ON},
    {SM8550_PMGR_GDSC_PCIE_0_PHY,  "pcie_0_phy",  SM8550_PMGR_DOM_GCC,      0x6c000u, 0u,      0x52020u, (1u << 3),
     QCOM_PMGR_GDSC_F_VOTABLE | QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF},
    {SM8550_PMGR_GDSC_PCIE_1,      "pcie_1",      SM8550_PMGR_DOM_GCC,      0x8d004u, 0u,      0x52020u, (1u << 1),
     QCOM_PMGR_GDSC_F_VOTABLE | QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF | QCOM_PMGR_GDSC_F_RET_ON},
    {SM8550_PMGR_GDSC_PCIE_1_PHY,  "pcie_1_phy",  SM8550_PMGR_DOM_GCC,      0x8e000u, 0u,      0x52020u, (1u << 4),
     QCOM_PMGR_GDSC_F_VOTABLE | QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF},
    {SM8550_PMGR_GDSC_USB30_PRIM,  "usb30_prim",  SM8550_PMGR_DOM_GCC,      0x39004u, 0u,      0u,       0u,
     QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF | QCOM_PMGR_GDSC_F_RET_ON},
    {SM8550_PMGR_GDSC_USB3_PHY,    "usb3_phy",    SM8550_PMGR_DOM_GCC,      0x50018u, 0u,      0u,       0u,
     QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF},
    {SM8550_PMGR_GDSC_UFS_PHY,     "ufs_phy",     SM8550_PMGR_DOM_GCC,      0x77004u, 0u,      0u,       0u,
     QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF},
    {SM8550_PMGR_GDSC_UFS_MEM_PHY, "ufs_mem_phy", SM8550_PMGR_DOM_GCC,      0x9e000u, 0u,      0u,       0u,
     QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF},
    {SM8550_PMGR_GDSC_MDSS_CORE,   "mdss_core",   SM8550_PMGR_DOM_DISP_CC,  0x9000u,  0u,      0u,       0u,
     QCOM_PMGR_GDSC_F_RETAIN_FF},
    {SM8550_PMGR_GDSC_GPU_CX,      "gpu_cx",      SM8550_PMGR_DOM_GPU_CC,   0x9108u,  0x953cu, 0u,       0u,
     QCOM_PMGR_GDSC_F_POLL_HW_CTRL | QCOM_PMGR_GDSC_F_RETAIN_MEM | QCOM_PMGR_GDSC_F_RETAIN_FF},
    {SM8550_PMGR_GDSC_GPU_GX,      "gpu_gx",      SM8550_PMGR_DOM_GPU_CC,   0x905cu,  0u,      0u,       0u, 0u},
    {SM8550_PMGR_GDSC_VIDEO_MVS0C, "video_mvs0c", SM8550_PMGR_DOM_VIDEO_CC, 0x804cu,  0u,      0u,       0u,
     QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF},
    {SM8550_PMGR_GDSC_VIDEO_MVS0,  "video_mvs0",  SM8550_PMGR_DOM_VIDEO_CC, 0x80a4u,  0u,      0u,       0u,
     QCOM_PMGR_GDSC_F_POLL_CFG_GDSCR | QCOM_PMGR_GDSC_F_RETAIN_FF},
};

/* 18 clocks gated atomically on CPU0 around cluster PSCI CPU_SUSPEND:
 * 5 USB30_PRIM CBCRs, 9 UFS_PHY CBCRs, and 4 TCSR_CC BI_TCXO clkrefs. */
static const QcomPmgrSleepClkDesc kSm8550SleepClks[] = {
    {"usb30_0",         SM8550_PMGR_DOM_GCC,     0x39088u, 0u,   0u},
    {"usb30_master",    SM8550_PMGR_DOM_GCC,     0x39018u, 0u,   0u},
    {"usb30_1",         SM8550_PMGR_DOM_GCC,     0x3908cu, 0u,   0u},
    {"usb30_sleep",     SM8550_PMGR_DOM_GCC,     0x39024u, 0u,   0u},
    {"usb30_mock_utmi", SM8550_PMGR_DOM_GCC,     0x39028u, 0u,   0u},

    {"ufs_axi",         SM8550_PMGR_DOM_GCC,     0x77018u, 0u,   0u},
    {"ufs_ahb",         SM8550_PMGR_DOM_GCC,     0x77024u, 0u,   0u},
    {"ufs_tx0",         SM8550_PMGR_DOM_GCC,     0x77028u, 0u,   0u},
    {"ufs_rx0",         SM8550_PMGR_DOM_GCC,     0x7702cu, 0u,   0u},
    {"ufs_unipro",      SM8550_PMGR_DOM_GCC,     0x77068u, 0u,   0u},
    {"ufs_ice",         SM8550_PMGR_DOM_GCC,     0x77074u, 0u,   0u},
    {"ufs_aux",         SM8550_PMGR_DOM_GCC,     0x770b0u, 0u,   0u},
    {"ufs_rx1",         SM8550_PMGR_DOM_GCC,     0x770ccu, 0u,   0u},
    {"ufs_aggr",        SM8550_PMGR_DOM_GCC,     0x770e4u, 0u,   0u},

    {"tcsr_pcie0_ref",  SM8550_PMGR_DOM_TCSR_CC, 0x100u,   1u, 100u},
    {"tcsr_usb3_ref",   SM8550_PMGR_DOM_TCSR_CC, 0x108u,   1u, 100u},
    {"tcsr_ufs_ref",    SM8550_PMGR_DOM_TCSR_CC, 0x110u,   1u, 100u},
    {"tcsr_usb2_ref",   SM8550_PMGR_DOM_TCSR_CC, 0x118u,   1u, 100u},
};

/* 30 official SM8550 SoC RPMh resources (19 BCMs + 11 ARCs; never include ddr.lvl or lnoc.lvl). */
static const QcomPmgrRpmhSpec kSm8550RpmhSpecs[] = {
    {"MC0",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_COUPLED_SRC,                                -1,                         0u, 0u, 1u, 1u},
    {"SH0",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_COUPLED_SRC,                                -1,                         0u, 0u, 1u, 1u},
    {"ACV",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK | QCOM_PMGR_RPMH_F_COUPLED_SRC, -1,                         0u, 0u, 0u, 0u},
    {"SN0",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP,                                                               -1,                         1u, 1u, 1u, 1u},
    {"CN0",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP,                                                               -1,                         0u, 0u, 1u, 1u},
    {"SH1",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK,                                -1,                         0u, 0u, 0u, 0u},
    {"MM1",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK,                                -1,                         0u, 0u, 0u, 0u},
    {"MM0",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP,                                                               SM8550_PMGR_GDSC_MDSS_CORE, 0u, 0u, 1u, 1u},
    {"SN7",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP,                                                               -1,                         0u, 0u, 0u, 0u},
    {"SN2",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP,                                                               -1,                         0u, 0u, 0u, 0u},
    {"SN1",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK,                                -1,                         0u, 0u, 0u, 1u},
    {"CE0",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK,                                -1,                         0u, 0u, 0u, 1u},
    {"CN1",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK,                                -1,                         0u, 0u, 0u, 1u},
    {"CO0",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK,                                -1,                         0u, 0u, 0u, 1u},
    {"LP0",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK,                                -1,                         0u, 0u, 0u, 1u},
    {"SN3",  QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_ENABLE_MASK,                                -1,                         0u, 0u, 0u, 1u},
    {"QUP0", QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP,                                                               -1,                         0u, 0u, 1u, 1u},
    {"QUP1", QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP,                                                               -1,                         0u, 0u, 1u, 1u},
    {"QUP2", QCOM_PMGR_RPMH_BCM, QCOM_PMGR_RPMH_F_SLEEP_DROP,                                                               -1,                         0u, 0u, 1u, 1u},

    {"xo.lvl",   QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP,                              -1,                         0u, 0u, 0xffffu, 0u},
    {"mxc.lvl",  QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_COUPLED_DST, -1,                       0u, 0u, 256u,    0u},
    {"cx.lvl",   QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP,                              -1,                         0u, 0u, 256u,    0u},
    {"mx.lvl",   QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP,                              -1,                         0u, 0u, 256u,    0u},
    {"ebi.lvl",  QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP,                              -1,                         0u, 0u, 256u,    0u},
    {"mmcx.lvl", QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP,                              SM8550_PMGR_GDSC_MDSS_CORE, 0u, 0u, 256u,    0u},
    {"gfx.lvl",  QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_SYNC_ZERO, -1,                         0u, 0u, 0u,      0u},
    {"mss.lvl",  QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_SYNC_ZERO, -1,                         0u, 0u, 0u,      0u},
    {"nsp.lvl",  QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_SYNC_ZERO, -1,                         0u, 0u, 0u,      0u},
    {"lcx.lvl",  QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_SYNC_ZERO, -1,                         0u, 0u, 0u,      0u},
    {"lmx.lvl",  QCOM_PMGR_RPMH_ARC, QCOM_PMGR_RPMH_F_SLEEP_DROP | QCOM_PMGR_RPMH_F_SYNC_ZERO, -1,                         0u, 0u, 0u,      0u},
};

static const char *const kSm8550AossQmpInitCmds[] = {
    "{class: cx_mol, res: cx, val: off}",
    "{class: ddr_mol, res: ddr, val: off}",
};

static const QcomPmgrSocDesc kSm8550SocDesc = {
    .soc_name            = "sm8550",
    .domains             = kSm8550Domains,
    .domain_count        = sizeof kSm8550Domains / sizeof kSm8550Domains[0],
    .gdscs               = kSm8550Gdscs,
    .gdsc_count          = sizeof kSm8550Gdscs / sizeof kSm8550Gdscs[0],
    .sleep_clks          = kSm8550SleepClks,
    .sleep_clk_count     = sizeof kSm8550SleepClks / sizeof kSm8550SleepClks[0],
    .rpmh_specs          = kSm8550RpmhSpecs,
    .rpmh_spec_count     = sizeof kSm8550RpmhSpecs / sizeof kSm8550RpmhSpecs[0],
    .aoss_qmp_init_cmds  = kSm8550AossQmpInitCmds,
    .aoss_qmp_init_count = sizeof kSm8550AossQmpInitCmds / sizeof kSm8550AossQmpInitCmds[0],
    .has_sleep_vote_reg  = 1u,
    .sleep_vote_dom      = SM8550_PMGR_DOM_GCC,
    .sleep_vote_reg      = 0x52024u,
    .rsc_active_first    = 0u,
    .rsc_active_count    = 3u,
    .rsc_sleep_first     = 3u,
    .rsc_sleep_count     = 2u,
    .rsc_wake_first      = 5u,
    .rsc_wake_count      = 2u,
};

const QcomPmgrSocDesc *sm8550_pmgr_soc_desc(void)
{
    return &kSm8550SocDesc;
}
