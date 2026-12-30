/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Layer 2a: Qualcomm SM8550 SoC-generic descriptor IDs (reusable across SM8550 boards). */
#ifndef SM8550_PMGR_H
#define SM8550_PMGR_H

#include "QcomPmgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- SM8550 MMIO register domains ---- */
enum {
    SM8550_PMGR_DOM_GCC      = 0,  /* 0x00100000 */
    SM8550_PMGR_DOM_DISP_CC  = 1,  /* 0x0af00000 */
    SM8550_PMGR_DOM_GPU_CC   = 2,  /* 0x03d90000 */
    SM8550_PMGR_DOM_VIDEO_CC = 3,  /* 0x0aaf0000 */
    SM8550_PMGR_DOM_TCSR_CC  = 4,  /* 0x01fd5000 */
    SM8550_PMGR_DOM_COUNT    = 5
};

/* ---- SM8550 GDSC power domains ---- */
enum {
    SM8550_PMGR_GDSC_PCIE_0 = 0,
    SM8550_PMGR_GDSC_PCIE_0_PHY,
    SM8550_PMGR_GDSC_PCIE_1,
    SM8550_PMGR_GDSC_PCIE_1_PHY,
    SM8550_PMGR_GDSC_USB30_PRIM,
    SM8550_PMGR_GDSC_USB3_PHY,
    SM8550_PMGR_GDSC_UFS_PHY,
    SM8550_PMGR_GDSC_UFS_MEM_PHY,
    SM8550_PMGR_GDSC_MDSS_CORE,
    SM8550_PMGR_GDSC_GPU_CX,
    SM8550_PMGR_GDSC_GPU_GX,
    SM8550_PMGR_GDSC_VIDEO_MVS0C,
    SM8550_PMGR_GDSC_VIDEO_MVS0,
    SM8550_PMGR_GDSC_COUNT
};

/* Returns the static SM8550 SoC description table (30 RPMh specs: 19 BCM + 11 ARC). */
const QcomPmgrSocDesc *sm8550_pmgr_soc_desc(void);

#ifdef __cplusplus
}
#endif
#endif /* SM8550_PMGR_H */
