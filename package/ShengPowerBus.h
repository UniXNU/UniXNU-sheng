// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 peripheral bus power helpers for Xiaomi Pad 6S Pro (sheng, SM8550):
//   - UFS Auto-Hibern8 (UFSHCI CAP bit 23 + AHIT reg 0x18 encoding/decoding)
//   - PCIe ASPM L1 capability check and Link Control mask update (WCN7850 + SM8550 PCIe0)
// Zero kernel dependencies; host-tested by package/tests/power_bus_host.cpp.
#ifndef SHENG_POWER_BUS_H
#define SHENG_POWER_BUS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- UFS Auto-Hibern8 (UFSHCI 2.1/3.1/4.0, CAP 0x00 bit 23, AHIT 0x18) ----
#define SHENG_UFS_CAP_AUTOH8_BIT   (1u << 23)
#define SHENG_UFS_AHIT_MAX_MS      1000u

static inline uint32_t sheng_ufs_ahit_encode_ms(uint32_t ms)
{
    if (ms == 0u) return 0u;
    if (ms > SHENG_UFS_AHIT_MAX_MS) ms = SHENG_UFS_AHIT_MAX_MS;
    // Scale 3 = 1 ms (10^3 us); timer bits [9:0] hold 1..1000 ms cleanly.
    return (3u << 10) | (ms & 0x3ffu);
}

static inline uint32_t sheng_ufs_ahit_decode_us(uint32_t ahit)
{
    const uint32_t timer = ahit & 0x3ffu;
    const uint32_t scale = (ahit >> 10) & 0x7u;
    if (timer == 0u || scale > 5u) return 0u;
    static const uint32_t kScaleUs[6] = {1u, 10u, 100u, 1000u, 10000u, 100000u};
    return timer * kScaleUs[scale];
}

// ---- PCIe ASPM L1 (PCIe Base Spec, LNKCAP +0x0c bit 11, LNKCTL +0x10 bits [1:0]) ----
#define SHENG_PCIE_LNKCAP_ASPM_L0S (1u << 10)
#define SHENG_PCIE_LNKCAP_ASPM_L1  (1u << 11)
#define SHENG_PCIE_LNKCTL_ASPM_MASK 0x3u
#define SHENG_PCIE_LNKCTL_ASPM_L1   0x2u

static inline int sheng_pcie_aspm_l1_supported(uint32_t rc_lnkcap, uint32_t ep_lnkcap)
{
    return ((rc_lnkcap & SHENG_PCIE_LNKCAP_ASPM_L1) != 0u &&
            (ep_lnkcap & SHENG_PCIE_LNKCAP_ASPM_L1) != 0u) ? 1 : 0;
}

// Updates only LNKCTL[1:0] (L1 only when enabled; 0 when disabled), preserving all other bits.
static inline uint32_t sheng_pcie_aspm_l1_word(uint32_t cur_lnkctl, int enable)
{
    return (cur_lnkctl & ~SHENG_PCIE_LNKCTL_ASPM_MASK) |
           (enable ? SHENG_PCIE_LNKCTL_ASPM_L1 : 0u);
}

#ifdef __cplusplus
}
#endif
#endif
