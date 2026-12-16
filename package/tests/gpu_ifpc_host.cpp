/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../GpuIfpc.h"
#include "../../../UniXNU/drivers/Adreno740/NativeAdrenoPwrupRegs.h"

static unsigned gChecks = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
    ++gChecks; \
} while (0)

struct MockGpu {
    uint32_t aperture = 0;
    uint32_t gras_br = 0x00000060u;
    uint32_t gras_bv = 0x00000061u;
    uint32_t writes = 0;
    uint32_t barriers = 0;
    uint32_t total_delay_us = 0;
    uint32_t drop_polls_remaining = 0;
    uint32_t drop_mask = 1u;
    uint32_t fence_ctrl_polls_remaining = 0;
    uint32_t last_reg = 0;
    uint32_t last_val = 0;
    bool fail_read = false;
    bool fail_write = false;
};

static int mockReadGpu(void *cookie, uint32_t reg, uint32_t *val)
{
    auto *m = static_cast<MockGpu *>(cookie);
    if (m->fail_read) return 1;
    if (reg == SHENG_A740_REG_GRAS_NC_MODE_CNTL) {
        if (m->aperture == SHENG_A740_PIPE_BR) { *val = m->gras_br; return 0; }
        if (m->aperture == SHENG_A740_PIPE_BV) { *val = m->gras_bv; return 0; }
        *val = 0xdead0000u;
        return 0;
    }
    *val = 0xa7400000u ^ reg;
    return 0;
}

static int mockWriteGpu(void *cookie, uint32_t reg, uint32_t val)
{
    auto *m = static_cast<MockGpu *>(cookie);
    if (m->fail_write) return 1;
    ++m->writes;
    m->last_reg = reg;
    m->last_val = val;
    if (reg == SHENG_A740_REG_CP_APERTURE_CNTL_HOST) m->aperture = val;
    return 0;
}

static int mockReadGmu(void *cookie, uint32_t gmu_dword, uint32_t *val)
{
    auto *m = static_cast<MockGpu *>(cookie);
    if (gmu_dword == SHENG_GMU_REG_AHB_FENCE_STATUS) {
        if (m->drop_polls_remaining > 0) {
            --m->drop_polls_remaining;
            *val = m->drop_mask;
        } else {
            *val = 0u;
        }
        return 0;
    }
    if (gmu_dword == SHENG_GMU_REG_AO_AHB_FENCE_CTRL) {
        if (m->fence_ctrl_polls_remaining > 0) {
            --m->fence_ctrl_polls_remaining;
            *val = 1u;
        } else {
            *val = 0u;
        }
        return 0;
    }
    return 1;
}

static void mockBarrier(void *cookie) { ++static_cast<MockGpu *>(cookie)->barriers; }
static void mockDelayUs(void *cookie, uint32_t us) { static_cast<MockGpu *>(cookie)->total_delay_us += us; }

static void testTableMatchesPinnedAdreno740(void)
{
    CHECK(SHENG_A740_PWRUP_REG_COUNT == NATIVE_ADRENO_A740_PWRUP_COUNT);
    for (size_t i = 0; i < NATIVE_ADRENO_A740_PWRUP_COUNT; ++i)
        CHECK(ShengA740PwrupRegs[i] == NativeAdrenoA740PwrupRegs[i]);
    CHECK(SHENG_A740_IFPC_REG_COUNT == 58u);
    CHECK(ShengA740IfpcRegs[0] == 0x0000b608u);
    CHECK(ShengA740IfpcRegs[4] == 0x0000b60cu);
    CHECK(ShengA740IfpcRegs[10] == 0x00000850u);
    CHECK(ShengA740IfpcRegs[57] == 0x0000087fu);
    CHECK(SHENG_A740_PWRUP_TOTAL_BYTES == 632u);
}

static void testPackPwrupLayout(void)
{
    MockGpu gpu;
    uint8_t buf[1024];
    memset(buf, 0x5a, sizeof buf);
    size_t written = 999;

    /* Reject undersized buffer cleanly */
    CHECK(sheng_gpu_ifpc_build_pwrup(mockReadGpu, mockWriteGpu, &gpu, buf, SHENG_A740_PWRUP_TOTAL_BYTES - 1, &written) == -1);
    CHECK(written == 0);

    CHECK(sheng_gpu_ifpc_build_pwrup(mockReadGpu, mockWriteGpu, &gpu, buf, sizeof buf, &written) == 0);
    CHECK(written == SHENG_A740_PWRUP_TOTAL_BYTES);
    /* Aperture must be restored to PIPE_NONE */
    CHECK(gpu.aperture == SHENG_A740_PIPE_NONE);

    /* Header: 3 zero lock words + {ifpc=58, preemption=16, dynamic=2} */
    const auto *words = reinterpret_cast<const uint32_t *>(buf);
    CHECK(words[0] == 0u && words[1] == 0u && words[2] == 0u);
    CHECK(buf[12] == 58u);
    CHECK(buf[13] == 16u);
    CHECK(buf[14] == 2u && buf[15] == 0u);

    /* Verify IFPC pairs */
    const uint32_t *cur = words + 4;
    for (uint32_t i = 0; i < SHENG_A740_IFPC_REG_COUNT; ++i) {
        CHECK(cur[0] == ShengA740IfpcRegs[i]);
        CHECK(cur[1] == (0xa7400000u ^ ShengA740IfpcRegs[i]));
        cur += 2;
    }
    /* Verify preemption pairs */
    for (uint32_t i = 0; i < SHENG_A740_PWRUP_REG_COUNT; ++i) {
        CHECK(cur[0] == ShengA740PwrupRegs[i]);
        CHECK(cur[1] == (0xa7400000u ^ ShengA740PwrupRegs[i]));
        cur += 2;
    }
    /* Verify dynamic triplets (PIPE_BR and PIPE_BV GRAS_NC_MODE_CNTL) */
    CHECK(cur[0] == SHENG_A740_PIPE_BR && cur[1] == SHENG_A740_REG_GRAS_NC_MODE_CNTL && cur[2] == gpu.gras_br);
    cur += 3;
    CHECK(cur[0] == SHENG_A740_PIPE_BV && cur[1] == SHENG_A740_REG_GRAS_NC_MODE_CNTL && cur[2] == gpu.gras_bv);
    cur += 3;
    CHECK(reinterpret_cast<const uint8_t *>(cur) - buf == static_cast<ptrdiff_t>(SHENG_A740_PWRUP_TOTAL_BYTES));
}

static void testFencedWrite(void)
{
    const sheng_gpu_ifpc_ops ops{mockReadGpu, mockWriteGpu, mockReadGmu, mockBarrier, mockDelayUs};

    /* Fast path: GX awake -> 1 write, 0 retries, 0 us delay */
    {
        MockGpu gpu;
        uint32_t retries = 99;
        CHECK(sheng_gpu_ifpc_fenced_write(&ops, &gpu, 0x0807u, 0x123u, 1u, &retries) == 0);
        CHECK(retries == 0u);
        CHECK(gpu.writes == 1u && gpu.barriers == 1u && gpu.total_delay_us == 0u);
        CHECK(gpu.last_reg == 0x0807u && gpu.last_val == 0x123u);
    }

    /* IFPC wake path: 12 dropped writes (~120 us wake) -> succeeds cleanly */
    {
        MockGpu gpu;
        gpu.drop_polls_remaining = 12u;
        uint32_t retries = 0;
        CHECK(sheng_gpu_ifpc_fenced_write(&ops, &gpu, 0x0807u, 0x456u, 1u, &retries) == 0);
        CHECK(retries == 12u);
        CHECK(gpu.writes == 13u && gpu.total_delay_us == 120u);
    }

    /* Second 1 ms round recovery: 105 dropped polls -> succeeds in round 2 */
    {
        MockGpu gpu;
        gpu.drop_polls_remaining = 105u;
        uint32_t retries = 0;
        CHECK(sheng_gpu_ifpc_fenced_write(&ops, &gpu, 0x0807u, 0x789u, 1u, &retries) == 0);
        CHECK(retries == 105u);
        CHECK(gpu.total_delay_us == 1050u);
    }

    /* Permanent hang (>2 ms): returns -3 timeout */
    {
        MockGpu gpu;
        gpu.drop_polls_remaining = 500u;
        uint32_t retries = 0;
        CHECK(sheng_gpu_ifpc_fenced_write(&ops, &gpu, 0x0807u, 0xabcu, 1u, &retries) == -3);
        CHECK(retries == 200u);
        CHECK(gpu.total_delay_us == 2000u);
    }
}

static void testIrqPollFence(void)
{
    const sheng_gpu_ifpc_ops ops{mockReadGpu, mockWriteGpu, mockReadGmu, mockBarrier, mockDelayUs};

    {
        MockGpu gpu;
        CHECK(sheng_gpu_ifpc_irq_poll_fence(&ops, &gpu) == 0);
        CHECK(gpu.total_delay_us == 0u);
    }
    {
        MockGpu gpu;
        gpu.fence_ctrl_polls_remaining = 7u;
        CHECK(sheng_gpu_ifpc_irq_poll_fence(&ops, &gpu) == 0);
        CHECK(gpu.total_delay_us == 7u);
    }
    {
        MockGpu gpu;
        gpu.fence_ctrl_polls_remaining = 200u;
        CHECK(sheng_gpu_ifpc_irq_poll_fence(&ops, &gpu) == -3);
        CHECK(gpu.total_delay_us == 100u);
    }
}

static void testLoadKeepalivePolicy(void)
{
    /* Clean bright desktop: stays in IFPC (unpaused) for 99.8% GX off */
    CHECK(sheng_gpu_ifpc_should_pause(3u, 3u, 0u, 0, 0, 0ull, 0) == 0);
    CHECK(sheng_gpu_ifpc_should_pause(3u, 3u, 80u, 0, 0, 0ull, 0) == 0);
    CHECK(sheng_gpu_ifpc_should_pause(4u, 3u, 249u, 0, 0, 0ull, 0) == 0);

    /* Active 3D / heavy load triggers immediate pause via any of the 3 signals */
    CHECK(sheng_gpu_ifpc_should_pause(3u, 3u, 0u, 1, 0, 0ull, 0) == 1);
    CHECK(sheng_gpu_ifpc_should_pause(5u, 3u, 0u, 0, 0, 0ull, 0) == 1);
    CHECK(sheng_gpu_ifpc_should_pause(3u, 3u, 250u, 0, 0, 0ull, 0) == 1);

    /* Hysteresis while paused: never flap on brief gaps, elevated OPP, or active render */
    CHECK(sheng_gpu_ifpc_should_pause(3u, 3u, 0u, 0, 0, 199999999ull, 1) == 1);
    CHECK(sheng_gpu_ifpc_should_pause(4u, 3u, 0u, 0, 0, 500000000ull, 1) == 1);
    CHECK(sheng_gpu_ifpc_should_pause(3u, 3u, 100u, 0, 0, 500000000ull, 1) == 1);
    CHECK(sheng_gpu_ifpc_should_pause(3u, 3u, 0u, 1, 0, 500000000ull, 1) == 1);

    /* Clean return to desktop after >= 200 ms quiet at floor resumes IFPC */
    CHECK(sheng_gpu_ifpc_should_pause(3u, 3u, 99u, 0, 0, 200000000ull, 1) == 0);
    CHECK(sheng_gpu_ifpc_should_pause(1u, 3u, 0u, 0, 0, 250000000ull, 1) == 0);

    /* panel_off ALWAYS overrides load pause so GX collapses immediately on screen off */
    CHECK(sheng_gpu_ifpc_should_pause(10u, 1u, 1000u, 1, 1, 0ull, 0) == 0);
    CHECK(sheng_gpu_ifpc_should_pause(10u, 1u, 1000u, 1, 1, 0ull, 1) == 0);
}

int main(void)
{
    testTableMatchesPinnedAdreno740();
    testPackPwrupLayout();
    testFencedWrite();
    testIrqPollFence();
    testLoadKeepalivePolicy();
    printf("gpu_ifpc_host: %u checks PASS\n", gChecks);
    return 0;
}
