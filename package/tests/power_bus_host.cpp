// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include <cstdlib>
#include "../ShengPowerBus.h"

static unsigned gChecks = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #expr); \
        std::exit(1); \
    } \
    ++gChecks; \
} while (0)

int main() {
    // 1. UFS Auto-Hibern8 AHIT encode/decode
    CHECK(sheng_ufs_ahit_encode_ms(0u) == 0u);
    CHECK(sheng_ufs_ahit_decode_us(0u) == 0u);
    const uint32_t ah15 = sheng_ufs_ahit_encode_ms(15u);
    CHECK(ah15 == ((3u << 10) | 15u));
    CHECK(sheng_ufs_ahit_decode_us(ah15) == 15000u);
    const uint32_t ah1000 = sheng_ufs_ahit_encode_ms(1000u);
    CHECK(sheng_ufs_ahit_decode_us(ah1000) == 1000000u);
    CHECK(sheng_ufs_ahit_encode_ms(5000u) == ah1000);
    CHECK(sheng_ufs_ahit_decode_us((6u << 10) | 10u) == 0u);
    CHECK(sheng_ufs_ahit_decode_us((2u << 10) | 50u) == 5000u);

    // 2. PCIe ASPM L1 capability & word masking
    CHECK(sheng_pcie_aspm_l1_supported(SHENG_PCIE_LNKCAP_ASPM_L1, SHENG_PCIE_LNKCAP_ASPM_L1) == 1);
    CHECK(sheng_pcie_aspm_l1_supported(SHENG_PCIE_LNKCAP_ASPM_L0S, SHENG_PCIE_LNKCAP_ASPM_L1) == 0);
    CHECK(sheng_pcie_aspm_l1_supported(SHENG_PCIE_LNKCAP_ASPM_L1, 0u) == 0);
    const uint32_t baseCtl = 0x10110040u; // upper LNKSTA + Common Clock bit 6
    CHECK(sheng_pcie_aspm_l1_word(baseCtl, 1) == (baseCtl | 0x2u));
    CHECK(sheng_pcie_aspm_l1_word(baseCtl | 0x3u, 1) == (baseCtl | 0x2u)); // clears L0s, sets L1 only
    CHECK(sheng_pcie_aspm_l1_word(baseCtl | 0x3u, 0) == baseCtl);

    std::printf("PASS power_bus_host: %u checks\n", gChecks);
    return 0;
}
