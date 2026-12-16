// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan tests for SM8550 GPU LLCC activation & GBIF routing (package/GpuLlcc.h).
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <map>
#include "../GpuLlcc.h"

namespace {
int gFails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++gFails; \
    } \
} while (0)

struct FakeHw {
    std::map<uint64_t, uint32_t> llcc;
    std::map<uint32_t, uint32_t> gpu;
    unsigned llccReads = 0, llccWrites = 0, gpuReads = 0, gpuWrites = 0, barriers = 0, delays = 0;
    // Fault injection knobs
    bool failActComplete = false;
    uint64_t corruptWriteAddr = 0; // if non-zero, writes to broadcast fail to propagate to this bank addr
    uint32_t corruptWriteMask = 0;
    bool gbifReadbackMismatch = false;
    bool gbifUnclocked = false;
    unsigned actPollTicksBeforeDone = 2;
    unsigned actPolls[32] = {};

    void initSm8550Cold(uint32_t version = 0x04010000u, uint32_t banks = 4u) {
        llcc.clear();
        gpu.clear();
        llccReads = llccWrites = gpuReads = gpuWrites = barriers = delays = 0;
        failActComplete = false;
        corruptWriteAddr = 0;
        corruptWriteMask = 0;
        gbifReadbackMismatch = false;
        gbifUnclocked = false;
        actPollTicksBeforeDone = 2;
        std::memset(actPolls, 0, sizeof actPolls);

        llcc[SHENG_LLCC_BASE + SHENG_LLCC_COMMON_OFF] = version;
        llcc[SHENG_LLCC_BASE + SHENG_LLCC_COMMON_OFF + 0xcu] = (banks << 28) | 0x00000004u;

        // Pre-populate realistic SM8550 active clients (SCID 1 CPUSS, SCID 18 MMUHWT, SCID 31 WRCACHE).
        const uint32_t otherMask = (1u << 1) | (1u << 18) | (1u << 31);
        for (unsigned b = 0; b <= SHENG_LLCC_BANKS; ++b) {
            const uint64_t base = (b < SHENG_LLCC_BANKS)
                ? (uint64_t(SHENG_LLCC_BASE) + uint64_t(b) * SHENG_LLCC_BANK_STRIDE)
                : uint64_t(SHENG_LLCC_BROADCAST);
            for (unsigned j = 0; j < SHENG_LLCC_BITMAP_REG_COUNT; ++j) {
                const uint32_t reg = sheng_llcc_bitmap_regs[j];
                uint32_t val = 0u;
                if (reg == SHENG_LLCC_REG_VICT_PRIO) val = UINT32_MAX; // v4.1/v5.0 hardware reset value
                else if (reg == SHENG_LLCC_REG_WRSC_EN) val = (1u << 1); // CPUSS write_scid_en=true
                else if (reg == 0xf00u) val = otherMask & ~(1u << 9) & ~(1u << 11);
                llcc[base + SHENG_LLCC_CFG_OFF + reg] = val;
            }
            for (unsigned slice : {SHENG_LLCC_SLICE_GPU, SHENG_LLCC_SLICE_GPUHTW}) {
                llcc[base + SHENG_LLCC_CFG_OFF + slice * 8u] = 0u;
                llcc[base + SHENG_LLCC_CFG_OFF + 4u + slice * 8u] = 0u;
                llcc[base + SHENG_LLCC_CFG_OFF + 0x100u + slice * 4u] = 0u;
                llcc[base + uint64_t(slice) * SHENG_LLCC_ACT_STRIDE + 4u] = 2u; // DEACTIVATE
            }
        }
        gpu[SHENG_A740_GBIF_SCACHE_CNTL0] = 0x00000010u;
        gpu[SHENG_A740_GBIF_SCACHE_CNTL1] = 0x00000000u;
    }

    static int rdLlcc(void *cookie, uint64_t phys, uint32_t *out) {
        auto *hw = static_cast<FakeHw *>(cookie);
        ++hw->llccReads;
        auto it = hw->llcc.find(phys);
        if (it == hw->llcc.end()) return -1;
        // Simulate asynchronous activation completing after actPollTicksBeforeDone polls.
        if (phys >= SHENG_LLCC_BASE && phys < SHENG_LLCC_BROADCAST) {
            const uint64_t offInBank = (phys - SHENG_LLCC_BASE) % SHENG_LLCC_BANK_STRIDE;
            if ((offInBank & 0xfffu) == 4u && (offInBank >> 12) < 32u) {
                const unsigned slice = unsigned(offInBank >> 12);
                if (hw->actPolls[slice] > 0u && !hw->failActComplete) {
                    if (hw->actPolls[slice] <= hw->actPollTicksBeforeDone * SHENG_LLCC_BANKS) {
                        ++hw->actPolls[slice];
                    } else {
                        it->second = 0x11u; // ACT_COMPLETE | ACTIVATE
                    }
                }
            }
        }
        *out = it->second;
        return 0;
    }

    static int wrLlcc(void *cookie, uint64_t phys, uint32_t val) {
        auto *hw = static_cast<FakeHw *>(cookie);
        ++hw->llccWrites;
        // Only broadcast writes are permitted.
        if (phys < SHENG_LLCC_BROADCAST || phys >= SHENG_LLCC_BROADCAST + 0x200000u) return -1;
        const uint64_t off = phys - SHENG_LLCC_BROADCAST;
        hw->llcc[phys] = val;
        // Propagate broadcast write to all 4 banks.
        for (unsigned b = 0; b < SHENG_LLCC_BANKS; ++b) {
            const uint64_t bankAddr = uint64_t(SHENG_LLCC_BASE) + uint64_t(b) * SHENG_LLCC_BANK_STRIDE + off;
            if (hw->corruptWriteAddr && bankAddr == hw->corruptWriteAddr) {
                hw->llcc[bankAddr] = val ^ hw->corruptWriteMask;
            } else {
                hw->llcc[bankAddr] = val;
            }
        }
        // Handle ACT_CTRL / ACT_CLEAR transitions.
        if (off < 32u * SHENG_LLCC_ACT_STRIDE) {
            const unsigned slice = unsigned(off >> 12);
            const unsigned reg = unsigned(off & 0xfffu);
            if (reg == 0u && val == 2u) {
                hw->actPolls[slice] = 1u; // arm completion countdown after falling edge of trigger
            } else if (reg == 8u && val == 1u) {
                for (unsigned b = 0; b < SHENG_LLCC_BANKS; ++b) {
                    const uint64_t stAddr = uint64_t(SHENG_LLCC_BASE) + uint64_t(b) * SHENG_LLCC_BANK_STRIDE +
                                            uint64_t(slice) * SHENG_LLCC_ACT_STRIDE + 4u;
                    hw->llcc[stAddr] &= ~0x10u; // clear ACT_COMPLETE, keep ACTIVATE (1)
                }
                hw->actPolls[slice] = 0u;
            }
        }
        return 0;
    }

    static int rdGpu(void *cookie, uint32_t reg, uint32_t *out) {
        auto *hw = static_cast<FakeHw *>(cookie);
        ++hw->gpuReads;
        if (hw->gbifUnclocked) { *out = UINT32_MAX; return 0; }
        *out = hw->gpu[reg];
        return 0;
    }

    static int wrGpu(void *cookie, uint32_t reg, uint32_t val) {
        auto *hw = static_cast<FakeHw *>(cookie);
        ++hw->gpuWrites;
        if (hw->gbifReadbackMismatch && reg == SHENG_A740_GBIF_SCACHE_CNTL0 && val == sheng_gpu_llcc_gbif_route0(9)) {
            hw->gpu[reg] = val ^ 0x400u; // simulate broken write
            return 0;
        }
        hw->gpu[reg] = val;
        return 0;
    }

    static void barrier(void *cookie) { ++static_cast<FakeHw *>(cookie)->barriers; }
    static void delayUs(void *cookie, unsigned) { ++static_cast<FakeHw *>(cookie)->delays; }

    ShengGpuLlccIo io() {
        return {this, rdLlcc, wrLlcc, rdGpu, wrGpu, barrier, delayUs};
    }
};

void testRegisterMathAndVersionChecks() {
    // SM8550 sm8550_data exact values verified against Linux llcc-qcom.c & a6xx_gpu.c.
    CHECK(sheng_gpu_llcc_attr1(3096u, false) == 0x30600010u);
    CHECK(sheng_gpu_llcc_attr1(512u, true) == 0x08000018u);
    CHECK(sheng_gpu_llcc_gbif_route0(9u) == 0x2500u);
    CHECK(sheng_gpu_llcc_gbif_route1(9u) == 0x1294a529u);

    // Bitmap wanted bits: SCID 9 sets 0xf20 (write_scid_en) & 0xf2c (write_scid_cacheable_en), clears others.
    const uint32_t seed = (1u << 1) | (1u << 9) | (1u << 11) | (1u << 18);
    CHECK(sheng_gpu_llcc_bitmap_want(SHENG_LLCC_REG_WRSC_EN, (1u << 1), 9u, false) == ((1u << 1) | (1u << 9)));
    CHECK(sheng_gpu_llcc_bitmap_want(SHENG_LLCC_REG_WRSC_CACH_EN, 0u, 9u, false) == (1u << 9));
    CHECK(sheng_gpu_llcc_bitmap_want(SHENG_LLCC_REG_VICT_PRIO, UINT32_MAX, 9u, false) == (UINT32_MAX & ~(1u << 9)));
    CHECK(sheng_gpu_llcc_bitmap_want(0xf00u, seed, 9u, false) == (seed & ~(1u << 9)));
    // SCID 11 (HTW): clears bit 11 in ALL 11 bitmap regs, never touches SCID 1/9/18.
    CHECK(sheng_gpu_llcc_bitmap_want(SHENG_LLCC_REG_WRSC_EN, seed, 11u, true) == (seed & ~(1u << 11)));
    CHECK(sheng_gpu_llcc_bitmap_want(SHENG_LLCC_REG_WRSC_CACH_EN, seed, 11u, true) == (seed & ~(1u << 11)));

    // Version checks: v4.1..v5.x with 4 banks accepted; older, v6, bad bank counts, and 0xffffffff rejected.
    CHECK(sheng_gpu_llcc_version_supported(0x04010000u, 4u));
    CHECK(sheng_gpu_llcc_version_supported(0x04010001u, 4u));
    CHECK(sheng_gpu_llcc_version_supported(0x05000000u, 4u));
    CHECK(!sheng_gpu_llcc_version_supported(0x04000000u, 4u));
    CHECK(!sheng_gpu_llcc_version_supported(0x02010000u, 4u));
    CHECK(!sheng_gpu_llcc_version_supported(0x06000000u, 4u));
    CHECK(!sheng_gpu_llcc_version_supported(UINT32_MAX, 4u));
    CHECK(!sheng_gpu_llcc_version_supported(0x04010000u, 2u));
    CHECK(!sheng_gpu_llcc_version_supported(0x04010000u, 0u));
}

void testSm8550ColdBringupAndRestart() {
    FakeHw hw;
    hw.initSm8550Cold(0x04010000u, 4u);
    ShengGpuLlccSliceState gpuS = {}, htwS = {};
    uint32_t reprograms = 0;
    volatile uint32_t tel[SHENG_LLCC_TEL_COUNT] = {};
    const auto io = hw.io();

    // 1. Disabled boot-arg (gpu-llcc=0): touches zero MMIO registers.
    sheng_gpu_llcc_configure(&io, false, &gpuS, &htwS, &reprograms, tel);
    CHECK(hw.llccReads == 0 && hw.llccWrites == 0 && hw.gpuReads == 0 && hw.gpuWrites == 0);
    CHECK(tel[SHENG_LLCC_TEL_ENABLED] == 0u && tel[SHENG_LLCC_TEL_GPU_STAGE] == 0u && tel[SHENG_LLCC_TEL_HTW_STAGE] == 0u);

    // 2. Cold bring-up on SM8550 v4.1 (4 banks): activates SCID 9 (3096 KiB), programs GBIF, activates SCID 11 (512 KiB).
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(gpuS.stage == 4u && htwS.stage == 3u && reprograms == 1u);
    CHECK(tel[SHENG_LLCC_TEL_ENABLED] == 1u);
    CHECK(tel[SHENG_LLCC_TEL_GPU_STAGE] == 4u && tel[SHENG_LLCC_TEL_HTW_STAGE] == 3u);
    CHECK(tel[SHENG_LLCC_TEL_REPROGRAMS] == 1u);
    CHECK(tel[SHENG_LLCC_TEL_VERSION] == 0x04010000u && tel[SHENG_LLCC_TEL_BANKS] == 4u);
    CHECK(tel[SHENG_LLCC_TEL_ROUTE0] == 0x2500u && tel[SHENG_LLCC_TEL_ROUTE1] == 0x1294a529u);
    CHECK(tel[SHENG_LLCC_TEL_GPU_BEFORE] == 2u && tel[SHENG_LLCC_TEL_GPU_AFTER] == 0x11u);
    CHECK(tel[SHENG_LLCC_TEL_HTW_BEFORE] == 2u && tel[SHENG_LLCC_TEL_HTW_AFTER] == 0x11u);
    CHECK(tel[SHENG_LLCC_TEL_FAIL_BANK] == 0u && tel[SHENG_LLCC_TEL_FAIL_OFF] == 0u && tel[SHENG_LLCC_TEL_FAIL_OBS] == 0u);

    // Verify all 4 banks have exact SM8550 attributes and preserved CPUSS/MMUHWT/WRCACHE bits!
    const uint32_t otherMask = (1u << 1) | (1u << 18) | (1u << 31);
    for (unsigned b = 0; b < SHENG_LLCC_BANKS; ++b) {
        const uint64_t base = uint64_t(SHENG_LLCC_BASE) + uint64_t(b) * SHENG_LLCC_BANK_STRIDE;
        CHECK(hw.llcc[base + SHENG_LLCC_CFG_OFF + 4u + 9u * 8u] == 0x30600010u);
        CHECK(hw.llcc[base + SHENG_LLCC_CFG_OFF + 0x100u + 9u * 4u] == 0x00ffffffu);
        CHECK(hw.llcc[base + SHENG_LLCC_CFG_OFF + 4u + 11u * 8u] == 0x08000018u);
        CHECK(hw.llcc[base + SHENG_LLCC_CFG_OFF + 0x100u + 11u * 4u] == 0x00ffffffu);
        CHECK(hw.llcc[base + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_WRSC_EN] == ((1u << 1) | (1u << 9)));
        CHECK(hw.llcc[base + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_WRSC_CACH_EN] == (1u << 9));
        CHECK(hw.llcc[base + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_VICT_PRIO] == (UINT32_MAX & ~(1u << 9) & ~(1u << 11)));
        CHECK(hw.llcc[base + SHENG_LLCC_CFG_OFF + 0xf00u] == otherMask);
        CHECK(hw.llcc[base + 9u * SHENG_LLCC_ACT_STRIDE + 4u] == 1u);  // ACTIVATE set, ACT_COMPLETE cleared
        CHECK(hw.llcc[base + 11u * SHENG_LLCC_ACT_STRIDE + 4u] == 1u);
    }

    // 3. Idempotent re-configure when slices already active: zero new LLCC writes, GBIF re-programmed cleanly.
    const unsigned llccWritesAfterCold = hw.llccWrites;
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(hw.llccWrites == llccWritesAfterCold);
    CHECK(gpuS.stage == 4u && htwS.stage == 3u && reprograms == 2u);

    // 4. Fast restart path after RBBM_SW_RESET_CMD zeroes GBIF_SCACHE_CNTL0/1: restores routing with 0 LLCC MMIO!
    hw.gpu[SHENG_A740_GBIF_SCACHE_CNTL0] = 0u;
    hw.gpu[SHENG_A740_GBIF_SCACHE_CNTL1] = 0u;
    const unsigned llccReadsBeforeRestart = hw.llccReads;
    const unsigned llccWritesBeforeRestart = hw.llccWrites;
    CHECK(sheng_gpu_llcc_reprogram_on_restart(&io, true, &gpuS, &htwS, &reprograms, tel));
    CHECK(hw.llccReads == llccReadsBeforeRestart && hw.llccWrites == llccWritesBeforeRestart);
    CHECK(hw.gpu[SHENG_A740_GBIF_SCACHE_CNTL0] == 0x2500u && hw.gpu[SHENG_A740_GBIF_SCACHE_CNTL1] == 0x1294a529u);
    CHECK(reprograms == 3u && tel[SHENG_LLCC_TEL_REPROGRAMS] == 3u && tel[SHENG_LLCC_TEL_GPU_STAGE] == 4u);
}

void testFailSafeAndRollback() {
    FakeHw hw;
    ShengGpuLlccSliceState gpuS = {}, htwS = {};
    uint32_t reprograms = 0;
    volatile uint32_t tel[SHENG_LLCC_TEL_COUNT] = {};
    const auto io = hw.io();

    // 1. Unsupported HW version (v6.0.0.0) -> bails at stage 1 with ZERO writes and ZERO GBIF touches.
    hw.initSm8550Cold(0x06000000u, 4u);
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(gpuS.stage == 1u && htwS.stage == 0u && hw.llccWrites == 0 && hw.gpuWrites == 0);
    CHECK(tel[SHENG_LLCC_TEL_VERSION] == 0x06000000u && tel[SHENG_LLCC_TEL_FAIL_OBS] == 0x06000000u);

    // 2. Bank-to-bank bitmap mismatch -> bails before ANY write.
    hw.initSm8550Cold();
    hw.llcc[SHENG_LLCC_BASE + 2u * SHENG_LLCC_BANK_STRIDE + SHENG_LLCC_CFG_OFF + 0xf10u] = 0x100u;
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(gpuS.stage == 1u && hw.llccWrites == 0 && hw.gpuWrites == 0);
    CHECK(tel[SHENG_LLCC_TEL_FAIL_BANK] == 2u && tel[SHENG_LLCC_TEL_FAIL_OFF] == 0xf10u);

    // 3. Broadcast register mismatch -> bails before ANY write.
    hw.initSm8550Cold();
    hw.llcc[SHENG_LLCC_BROADCAST + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_WRSC_EN] = 0u;
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(gpuS.stage == 1u && hw.llccWrites == 0 && hw.gpuWrites == 0);
    CHECK(tel[SHENG_LLCC_TEL_FAIL_BANK] == SHENG_LLCC_FAIL_SRC_BROADCAST);

    // 4. Write readback failure on bank 3 -> full rollback of ATTR1, ATTR2, and bitmaps; never activates or touches GBIF!
    hw.initSm8550Cold();
    hw.corruptWriteAddr = SHENG_LLCC_BASE + 3u * SHENG_LLCC_BANK_STRIDE + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_WRSC_CACH_EN;
    hw.corruptWriteMask = (1u << 9);
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(gpuS.stage == 1u && hw.gpuWrites == 0);
    CHECK(tel[SHENG_LLCC_TEL_FAIL_BANK] == 3u && tel[SHENG_LLCC_TEL_FAIL_OFF] == SHENG_LLCC_REG_WRSC_CACH_EN);
    // Verify bank 0 rolled back cleanly to original values!
    CHECK(hw.llcc[SHENG_LLCC_BASE + SHENG_LLCC_CFG_OFF + 4u + 9u * 8u] == 0u);
    CHECK(hw.llcc[SHENG_LLCC_BASE + SHENG_LLCC_CFG_OFF + 0x100u + 9u * 4u] == 0u);
    CHECK(hw.llcc[SHENG_LLCC_BASE + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_WRSC_EN] == (1u << 1));
    CHECK(hw.llcc[SHENG_LLCC_BASE + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_WRSC_CACH_EN] == 0u);
    CHECK(hw.llcc[SHENG_LLCC_BASE + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_VICT_PRIO] == UINT32_MAX);

    // 5. Activation poll timeout -> stops at stage 2, never writes GBIF!
    hw.initSm8550Cold();
    hw.failActComplete = true;
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(gpuS.stage == 2u && htwS.stage == 0u && hw.gpuWrites == 0 && hw.delays == SHENG_LLCC_ACT_POLL_US);

    // 6. GBIF readback mismatch -> restores previous CNTL0/CNTL1, stops at stage 3, skips HTW!
    hw.initSm8550Cold();
    hw.gbifReadbackMismatch = true;
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(gpuS.stage == 3u && htwS.stage == 0u);
    CHECK(hw.gpu[SHENG_A740_GBIF_SCACHE_CNTL0] == 0x00000010u);
    CHECK(hw.gpu[SHENG_A740_GBIF_SCACHE_CNTL1] == 0x00000000u);
    CHECK(tel[SHENG_LLCC_TEL_FAIL_BANK] == SHENG_LLCC_FAIL_SRC_GBIF);

    // 7. GBIF unclocked (reads 0xffffffff) -> aborts cleanly without writing GBIF!
    hw.initSm8550Cold();
    hw.gbifUnclocked = true;
    sheng_gpu_llcc_configure(&io, true, &gpuS, &htwS, &reprograms, tel);
    CHECK(gpuS.stage == 3u && htwS.stage == 0u && hw.gpuWrites == 0);
}
} // namespace

int main() {
    testRegisterMathAndVersionChecks();
    testSm8550ColdBringupAndRestart();
    testFailSafeAndRollback();
    if (gFails) {
        std::fprintf(stderr, "gpu_llcc_host: %d failures\n", gFails);
        return 1;
    }
    std::printf("PASS: gpu_llcc_host (SM8550 v4.1 SCID 9/11 math, bring-up, restart, fail-safe & rollback)\n");
    return 0;
}
