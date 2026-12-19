/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <atomic>
#include <pthread.h>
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

struct GuardMock {
    uint32_t gx_status = 0u;           /* 0 = GX powered & clocked; 3 = GX collapsed */
    uint32_t ahb_fence_status = 0u;    /* 0 = clean; bits 0..1 = drop flags */
    uint32_t fence_ctrl_polls = 0u;    /* polls returning 2 before returning fence_ctrl_final */
    uint32_t fence_ctrl_final = 0u;    /* 0 = ALLOW; 2 = DROP */
    uint32_t keepalive_hw = 0u;
    uint32_t keepalive_wr_1 = 0u;
    uint32_t keepalive_wr_0 = 0u;
    uint32_t raw_gx_reads = 0u;
    uint32_t raw_gx_writes = 0u;
    uint32_t last_gx_reg = 0u;
    uint32_t last_gx_val = 0u;
    uint32_t barriers = 0u;
    uint32_t delay_us = 0u;
    uint32_t irq_disable_calls = 0u;
    uint32_t irq_restore_calls = 0u;
    uint32_t irq_disabled_depth = 0u;
    uint32_t oob_acq_calls = 0u;
    uint32_t oob_rel_calls = 0u;
    int oob_rel_last_did_set = -1;
    bool fail_gmu_write = false;
    bool fail_gx_read = false;
    bool fail_gx_write = false;
    bool oob_should_succeed = true;
    bool oob_already_held = false;
    bool oob_wakes_gx = true;
    bool allow_sticky_ahb_status = false;
    /* Optional hook invoked during raw GX read to simulate a nested hard IRQ (gpuIrq). */
    void (*on_gx_read_irq)(GuardMock *m) = nullptr;
    sheng_gpu_ifpc_keepalive_t *ka_ptr = nullptr;
    const sheng_gpu_ifpc_guard_ops *ops_ptr = nullptr;
};

static int gmReadGpu(void *cookie, uint32_t reg, uint32_t *val)
{
    auto *m = static_cast<GuardMock *>(cookie);
    /* Hardware safety invariant: raw GX MMIO MUST NEVER happen while GX is off, fenced, or dirty. */
    CHECK((m->gx_status & SHENG_GMU_GX_OFF_MASK) == 0u);
    if (!m->allow_sticky_ahb_status) {
        CHECK((m->ahb_fence_status & SHENG_GMU_AHB_FENCE_DROP_MASK) == 0u);
    }
    CHECK(m->fence_ctrl_final == 0u && m->fence_ctrl_polls == 0u);
    if (m->on_gx_read_irq) m->on_gx_read_irq(m);
    if (m->fail_gx_read) return 1;
    ++m->raw_gx_reads;
    m->last_gx_reg = reg;
    *val = 0x74000000u | (reg & 0xffffu);
    return 0;
}

static int gmWriteGpu(void *cookie, uint32_t reg, uint32_t val)
{
    auto *m = static_cast<GuardMock *>(cookie);
    /* Hardware safety invariant: raw GX MMIO MUST NEVER happen while GX is off, fenced, or dirty. */
    CHECK((m->gx_status & SHENG_GMU_GX_OFF_MASK) == 0u);
    if (!m->allow_sticky_ahb_status) {
        CHECK((m->ahb_fence_status & SHENG_GMU_AHB_FENCE_DROP_MASK) == 0u);
    }
    CHECK(m->fence_ctrl_final == 0u && m->fence_ctrl_polls == 0u);
    if (m->fail_gx_write) return 1;
    ++m->raw_gx_writes;
    m->last_gx_reg = reg;
    m->last_gx_val = val;
    return 0;
}

static int gmReadGmu(void *cookie, uint32_t dword, uint32_t *val)
{
    auto *m = static_cast<GuardMock *>(cookie);
    if (dword == SHENG_GMU_REG_GX_STATUS) { *val = m->gx_status; return 0; }
    if (dword == SHENG_GMU_REG_AHB_FENCE_STATUS) { *val = m->ahb_fence_status; return 0; }
    if (dword == SHENG_GMU_REG_AO_AHB_FENCE_CTRL) {
        if (m->fence_ctrl_polls > 0u) {
            --m->fence_ctrl_polls;
            *val = 2u;
        } else {
            *val = m->fence_ctrl_final;
        }
        return 0;
    }
    return 1;
}

static int gmWriteGmu(void *cookie, uint32_t dword, uint32_t val)
{
    auto *m = static_cast<GuardMock *>(cookie);
    if (m->fail_gmu_write) return 1;
    if (dword == SHENG_GMU_REG_KEEPALIVE) {
        /* Every KEEPALIVE write must occur with local IRQs disabled under the spinlock. */
        CHECK(m->irq_disabled_depth > 0u);
        m->keepalive_hw = val;
        if (val != 0u) ++m->keepalive_wr_1;
        else ++m->keepalive_wr_0;
        return 0;
    }
    return 1;
}

static void gmBarrier(void *cookie) { ++static_cast<GuardMock *>(cookie)->barriers; }
static void gmDelayUs(void *cookie, uint32_t us) { static_cast<GuardMock *>(cookie)->delay_us += us; }

static uint32_t gmIrqDisable(void *cookie)
{
    auto *m = static_cast<GuardMock *>(cookie);
    ++m->irq_disable_calls;
    const uint32_t prev = (m->irq_disabled_depth == 0u) ? 1u : 0u;
    ++m->irq_disabled_depth;
    return prev;
}

static void gmIrqRestore(void *cookie, uint32_t state)
{
    auto *m = static_cast<GuardMock *>(cookie);
    ++m->irq_restore_calls;
    CHECK(m->irq_disabled_depth > 0u);
    --m->irq_disabled_depth;
    if (state != 0u) CHECK(m->irq_disabled_depth == 0u);
}

static int gmOobAcquire(void *cookie, int *did_set_oob)
{
    auto *m = static_cast<GuardMock *>(cookie);
    ++m->oob_acq_calls;
    if (did_set_oob) *did_set_oob = 0;
    if (!m->oob_should_succeed) return -2;
    if (m->oob_already_held) return 0;
    if (did_set_oob) *did_set_oob = 1;
    if (m->oob_wakes_gx) {
        m->gx_status = 0u;
        m->ahb_fence_status = 0u;
        m->fence_ctrl_polls = 0u;
        m->fence_ctrl_final = 0u;
    }
    return 0;
}

static void gmOobRelease(void *cookie, int did_set_oob)
{
    auto *m = static_cast<GuardMock *>(cookie);
    ++m->oob_rel_calls;
    m->oob_rel_last_did_set = did_set_oob;
}

static void nestedGpuIrqDuringRead(GuardMock *m)
{
    /* Simulates hard IRQ gpuIrq() firing while outer ringRead()/logFaultIrq() already holds KEEPALIVE. */
    CHECK(m->keepalive_hw == 1u);
    CHECK(sheng_gpu_ifpc_keepalive_refcount(m->ka_ptr) == 1u);
    CHECK(sheng_gpu_ifpc_keepalive_acquire(m->ops_ptr, m, m->ka_ptr) == 0);
    CHECK(sheng_gpu_ifpc_keepalive_refcount(m->ka_ptr) == 2u);
    CHECK(m->keepalive_hw == 1u);
    CHECK(m->keepalive_wr_1 == 1u); /* No redundant 0->1 write */
    CHECK(sheng_gpu_ifpc_irq_poll_fence(m->ops_ptr->base, m) == 0);
    CHECK(sheng_gpu_ifpc_keepalive_release(m->ops_ptr, m, m->ka_ptr) == 0);
    /* CRITICAL: hard IRQ release MUST NOT drop KEEPALIVE to 0 while outer holder is still active! */
    CHECK(sheng_gpu_ifpc_keepalive_refcount(m->ka_ptr) == 1u);
    CHECK(m->keepalive_hw == 1u);
    CHECK(m->keepalive_wr_0 == 0u);
}

static void testKeepaliveRefcountAndIrqNesting(void)
{
    const sheng_gpu_ifpc_ops base{gmReadGpu, gmWriteGpu, gmReadGmu, gmBarrier, gmDelayUs};
    const sheng_gpu_ifpc_guard_ops ops{&base, gmWriteGmu, gmIrqDisable, gmIrqRestore, nullptr, nullptr};

    /* 1. Nested logFaultIrq + gpuIrq: KEEPALIVE stays 1 until outermost holder releases */
    {
        GuardMock m;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        CHECK(sheng_gpu_ifpc_keepalive_acquire(&ops, &m, &ka) == 0);
        CHECK(m.keepalive_hw == 1u && m.keepalive_wr_1 == 1u && m.keepalive_wr_0 == 0u);
        CHECK(sheng_gpu_ifpc_keepalive_refcount(&ka) == 1u);

        /* Hard IRQ interrupts logFaultIrq */
        CHECK(sheng_gpu_ifpc_keepalive_acquire(&ops, &m, &ka) == 0);
        CHECK(m.keepalive_hw == 1u && m.keepalive_wr_1 == 1u && m.keepalive_wr_0 == 0u);
        CHECK(sheng_gpu_ifpc_keepalive_refcount(&ka) == 2u);

        /* Concurrent ifpcResumeFromLoad clear_if_idle must skip while ref > 0 */
        CHECK(sheng_gpu_ifpc_keepalive_clear_if_idle(&ops, &m, &ka) == 1);
        CHECK(m.keepalive_hw == 1u && m.keepalive_wr_0 == 0u);

        /* Hard IRQ exits: ref 2->1, MUST NOT write KEEPALIVE=0 */
        CHECK(sheng_gpu_ifpc_keepalive_release(&ops, &m, &ka) == 0);
        CHECK(m.keepalive_hw == 1u && m.keepalive_wr_0 == 0u);
        CHECK(sheng_gpu_ifpc_keepalive_refcount(&ka) == 1u);

        /* logFaultIrq exits: ref 1->0, NOW writes KEEPALIVE=0 */
        CHECK(sheng_gpu_ifpc_keepalive_release(&ops, &m, &ka) == 0);
        CHECK(m.keepalive_hw == 0u && m.keepalive_wr_0 == 1u);
        CHECK(sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
        CHECK(m.irq_disabled_depth == 0u);

        /* clear_if_idle now succeeds when ref == 0 */
        CHECK(sheng_gpu_ifpc_keepalive_clear_if_idle(&ops, &m, &ka) == 0);
        CHECK(m.keepalive_hw == 0u && m.keepalive_wr_0 == 2u);

        /* Underflow protection */
        CHECK(sheng_gpu_ifpc_keepalive_release(&ops, &m, &ka) == -1);
        CHECK(sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
        CHECK(m.keepalive_wr_0 == 2u);
    }

    /* 2. GMU write failure on 0->1 leaves refcount at 0 and lock released */
    {
        GuardMock m;
        m.fail_gmu_write = true;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        CHECK(sheng_gpu_ifpc_keepalive_acquire(&ops, &m, &ka) == -2);
        CHECK(sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
        CHECK(m.irq_disabled_depth == 0u);
        m.fail_gmu_write = false;
        CHECK(sheng_gpu_ifpc_keepalive_acquire(&ops, &m, &ka) == 0);
        CHECK(sheng_gpu_ifpc_keepalive_release(&ops, &m, &ka) == 0);
    }
}

struct SmpStressCtx {
    sheng_gpu_ifpc_keepalive_t ka{0u};
    std::atomic<uint32_t> hw_keepalive{0u};
    std::atomic<uint32_t> active_holders{0u};
    std::atomic<uint32_t> violations{0u};
    std::atomic<uint32_t> wr1{0u};
    std::atomic<uint32_t> wr0{0u};
};

static int smpWriteGmu(void *cookie, uint32_t dword, uint32_t val)
{
    auto *ctx = static_cast<SmpStressCtx *>(cookie);
    if (dword != SHENG_GMU_REG_KEEPALIVE) return 1;
    ctx->hw_keepalive.store(val, std::memory_order_release);
    if (val) ctx->wr1.fetch_add(1u, std::memory_order_relaxed);
    else ctx->wr0.fetch_add(1u, std::memory_order_relaxed);
    return 0;
}

static void smpBarrier(void *) { std::atomic_thread_fence(std::memory_order_seq_cst); }

static void *smpWorker(void *arg)
{
    auto *ctx = static_cast<SmpStressCtx *>(arg);
    const sheng_gpu_ifpc_ops base{nullptr, nullptr, nullptr, smpBarrier, nullptr};
    const sheng_gpu_ifpc_guard_ops ops{&base, smpWriteGmu, nullptr, nullptr, nullptr, nullptr};
    for (unsigned i = 0; i < 4000u; ++i) {
        if (sheng_gpu_ifpc_keepalive_acquire(&ops, ctx, &ctx->ka) != 0) {
            ctx->violations.fetch_add(1u, std::memory_order_relaxed);
            continue;
        }
        ctx->active_holders.fetch_add(1u, std::memory_order_acq_rel);
        /* While we hold a keepalive ref, hardware KEEPALIVE MUST remain 1. */
        if (ctx->hw_keepalive.load(std::memory_order_acquire) != 1u) {
            ctx->violations.fetch_add(1u, std::memory_order_relaxed);
        }
        if ((i & 7u) == 0u) {
            /* Nested re-acquire (like IRQ or nested helper) */
            if (sheng_gpu_ifpc_keepalive_acquire(&ops, ctx, &ctx->ka) != 0 ||
                ctx->hw_keepalive.load(std::memory_order_acquire) != 1u ||
                sheng_gpu_ifpc_keepalive_release(&ops, ctx, &ctx->ka) != 0 ||
                ctx->hw_keepalive.load(std::memory_order_acquire) != 1u) {
                ctx->violations.fetch_add(1u, std::memory_order_relaxed);
            }
        }
        ctx->active_holders.fetch_sub(1u, std::memory_order_acq_rel);
        if (sheng_gpu_ifpc_keepalive_release(&ops, ctx, &ctx->ka) != 0) {
            ctx->violations.fetch_add(1u, std::memory_order_relaxed);
        }
    }
    return nullptr;
}

static void testKeepaliveSmpConcurrency(void)
{
    SmpStressCtx ctx;
    pthread_t threads[4];
    for (int i = 0; i < 4; ++i) CHECK(pthread_create(&threads[i], nullptr, smpWorker, &ctx) == 0);
    for (int i = 0; i < 4; ++i) CHECK(pthread_join(threads[i], nullptr) == 0);
    CHECK(ctx.violations.load() == 0u);
    CHECK(ctx.active_holders.load() == 0u);
    CHECK(sheng_gpu_ifpc_keepalive_refcount(&ctx.ka) == 0u);
    CHECK(ctx.hw_keepalive.load() == 0u);
    CHECK(ctx.wr1.load() > 0u && ctx.wr1.load() == ctx.wr0.load());
}

static void testFencedReadAndNonWptrWrite(void)
{
    const sheng_gpu_ifpc_ops base{gmReadGpu, gmWriteGpu, gmReadGmu, gmBarrier, gmDelayUs};
    const sheng_gpu_ifpc_guard_ops ops{&base, gmWriteGmu, gmIrqDisable, gmIrqRestore, gmOobAcquire, gmOobRelease};
    const sheng_gpu_ifpc_guard_ops opsNoOob{&base, gmWriteGmu, gmIrqDisable, gmIrqRestore, nullptr, nullptr};

    /* 1. GX already awake & unfenced: read & non-WPTR write succeed via KEEPALIVE with 0 OOB calls */
    {
        GuardMock m;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        uint32_t val = 0xbadu;
        CHECK(sheng_gpu_ifpc_fenced_read(&ops, &m, &ka, 0x0210u, &val) == 0);
        CHECK(val == 0x74000210u && m.raw_gx_reads == 1u && m.oob_acq_calls == 0u);
        CHECK(m.keepalive_hw == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);

        CHECK(sheng_gpu_ifpc_fenced_reg_write(&ops, &m, &ka, 0x3c45u, 0x3u) == 0);
        CHECK(m.raw_gx_writes == 1u && m.last_gx_reg == 0x3c45u && m.last_gx_val == 0x3u);
        CHECK(m.oob_acq_calls == 0u && m.keepalive_hw == 0u);
    }

    /* 2. Hard IRQ nested inside fenced_read: KEEPALIVE stays 1 across IRQ and drops cleanly at end */
    {
        GuardMock m;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        m.on_gx_read_irq = nestedGpuIrqDuringRead;
        m.ka_ptr = &ka;
        m.ops_ptr = &ops;
        uint32_t val = 0u;
        CHECK(sheng_gpu_ifpc_fenced_read(&ops, &m, &ka, 0x0821u, &val) == 0);
        CHECK(val == 0x74000821u && m.raw_gx_reads == 1u);
        CHECK(m.keepalive_hw == 0u && m.keepalive_wr_1 == 1u && m.keepalive_wr_0 == 1u);
        CHECK(sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
    }

    /* 3. GX collapsed in IFPC: OOB fallback wakes GX cleanly for both read and non-WPTR write */
    {
        GuardMock m;
        m.gx_status = 3u;
        m.ahb_fence_status = 1u;
        m.fence_ctrl_final = 2u;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        uint32_t val = 0u;
        CHECK(sheng_gpu_ifpc_fenced_read(&ops, &m, &ka, 0x0928u, &val) == 0);
        CHECK(val == 0x74000928u && m.raw_gx_reads == 1u);
        CHECK(m.oob_acq_calls == 1u && m.oob_rel_calls == 1u && m.oob_rel_last_did_set == 1);
        CHECK(m.keepalive_hw == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);

        /* Collapse again and test non-WPTR write (e.g., GBIF_HALT 0x3c45) */
        m.gx_status = 3u;
        m.fence_ctrl_final = 2u;
        CHECK(sheng_gpu_ifpc_fenced_reg_write(&ops, &m, &ka, 0x3c45u, 1u) == 0);
        CHECK(m.raw_gx_writes == 1u && m.last_gx_reg == 0x3c45u && m.last_gx_val == 1u);
        CHECK(m.oob_acq_calls == 2u && m.oob_rel_calls == 2u && m.oob_rel_last_did_set == 1);
    }

    /* 4. OOB already held by load-pause (did_set_oob=0): oob_release receives 0 (does not drop pause OOB) */
    {
        GuardMock m;
        m.fence_ctrl_polls = 105u; /* initial 100 us poll times out, then clears by 2nd poll */
        m.fence_ctrl_final = 0u;
        m.oob_already_held = true;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        uint32_t val = 0u;
        CHECK(sheng_gpu_ifpc_fenced_read(&ops, &m, &ka, 0x0a66u, &val) == 0);
        CHECK(val == 0x74000a66u && m.oob_acq_calls == 1u && m.oob_rel_calls == 1u && m.oob_rel_last_did_set == 0);
    }

    /* 5. Wake failure (OOB fails while GX collapsed/fenced): FAIL CLOSED with 0 raw GX MMIO! */
    {
        GuardMock m;
        m.gx_status = 3u;
        m.fence_ctrl_final = 2u;
        m.oob_should_succeed = false;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        uint32_t val = 0xdeadbeefu;
        CHECK(sheng_gpu_ifpc_fenced_read(&ops, &m, &ka, 0x0210u, &val) < 0);
        CHECK(val == 0u && m.raw_gx_reads == 0u && m.oob_acq_calls == 1u && m.oob_rel_calls == 0u);
        CHECK(m.keepalive_hw == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);

        CHECK(sheng_gpu_ifpc_fenced_reg_write(&ops, &m, &ka, 0x3c45u, 1u) < 0);
        CHECK(m.raw_gx_writes == 0u && m.oob_acq_calls == 2u && m.oob_rel_calls == 0u);
        CHECK(m.keepalive_hw == 0u && sheng_gpu_ifpc_keepalive_refcount(&ka) == 0u);
    }

    /* 6. OOB acks, but GX still reports GX_OFF (bit 0/1) or AHB_FENCE_STATUS dirty: FAIL CLOSED, 0 GX MMIO! */
    {
        GuardMock m;
        m.gx_status = 1u; /* GDSC power off */
        m.oob_wakes_gx = false;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        uint32_t val = 0x1234u;
        CHECK(sheng_gpu_ifpc_fenced_read(&ops, &m, &ka, 0x0210u, &val) < 0);
        CHECK(val == 0u && m.raw_gx_reads == 0u && m.oob_rel_calls == 1u && m.keepalive_hw == 0u);

        m.gx_status = 0u;
        m.ahb_fence_status = 2u; /* WRITEDROPPED1 dirty */
        CHECK(sheng_gpu_ifpc_fenced_reg_write(&ops, &m, &ka, 0x0016u, 1u) < 0);
        CHECK(m.raw_gx_writes == 0u && m.oob_rel_calls == 2u && m.keepalive_hw == 0u);
    }

    /* 7. No OOB callback available (e.g. IRQ context) while fenced: FAIL CLOSED, 0 GX MMIO! */
    {
        GuardMock m;
        m.fence_ctrl_final = 2u;
        sheng_gpu_ifpc_keepalive_t ka = {0u};
        uint32_t val = 0x5555u;
        CHECK(sheng_gpu_ifpc_fenced_read(&opsNoOob, &m, &ka, 0x0210u, &val) < 0);
        CHECK(val == 0u && m.raw_gx_reads == 0u && m.keepalive_hw == 0u);
        CHECK(sheng_gpu_ifpc_fenced_reg_write(&opsNoOob, &m, &ka, 0x3c45u, 1u) < 0);
        CHECK(m.raw_gx_writes == 0u && m.keepalive_hw == 0u);
    }
}

static void testGpuRestartSafetyGate(void)
{
    const sheng_gpu_ifpc_ops base{gmReadGpu, gmWriteGpu, gmReadGmu, gmBarrier, gmDelayUs};

    /* 1. gmuSetOobGpuSet() failed under IFPC -> ABORT_OOB_FAILED, 0 GX MMIO, keep_ifpc_active=1, no restoreIfpc */
    {
        GuardMock m;
        m.gx_status = 3u;
        m.fence_ctrl_final = 2u;
        sheng_gpu_restart_gate_result g{};
        sheng_gpu_ifpc_evaluate_restart(&base, &m, /*ifpc_was_active=*/1, /*oob_wake_ok=*/0, /*live_gmu=*/1, &g);
        CHECK(g.verdict == SHENG_GPU_RESTART_ABORT_OOB_FAILED);
        CHECK(g.gx_readable == 0);
        CHECK(g.keep_ifpc_active == 1);
        CHECK(g.restore_ifpc_on_fail == 0);
        CHECK(m.raw_gx_reads == 0u && m.raw_gx_writes == 0u);
    }

    /* 2. Live GMU with gpu-ifpc=1 and wake OK + GX clean -> FAIL_CLOSED_GMU (NO RBBM_SW_RESET_CMD, diag readable) */
    {
        GuardMock m;
        sheng_gpu_restart_gate_result g{};
        sheng_gpu_ifpc_evaluate_restart(&base, &m, /*ifpc_was_active=*/1, /*oob_wake_ok=*/1, /*live_gmu=*/1, &g);
        CHECK(g.verdict == SHENG_GPU_RESTART_FAIL_CLOSED_GMU);
        CHECK(g.gx_readable == 1);
        CHECK(g.keep_ifpc_active == 0);
        CHECK(g.restore_ifpc_on_fail == 0);
        CHECK(m.raw_gx_writes == 0u);
    }

    /* 3. Live GMU with gpu-acd=1 (gpu-ifpc=0) and GX clean -> FAIL_CLOSED_GMU (NO RBBM_SW_RESET_CMD!) */
    {
        GuardMock m;
        sheng_gpu_restart_gate_result g{};
        sheng_gpu_ifpc_evaluate_restart(&base, &m, /*ifpc_was_active=*/0, /*oob_wake_ok=*/1, /*live_gmu=*/1, &g);
        CHECK(g.verdict == SHENG_GPU_RESTART_FAIL_CLOSED_GMU);
        CHECK(g.gx_readable == 1);
        CHECK(g.keep_ifpc_active == 0);
        CHECK(g.restore_ifpc_on_fail == 0);
    }

    /* 4. Live GMU with IFPC wake acked, but GX still off or AHB dirty -> ABORT_GX_NOT_READY, keep_ifpc_active=1 */
    {
        GuardMock m;
        m.gx_status = 2u; /* GX_HM_CLK_OFF */
        sheng_gpu_restart_gate_result g{};
        sheng_gpu_ifpc_evaluate_restart(&base, &m, /*ifpc_was_active=*/1, /*oob_wake_ok=*/1, /*live_gmu=*/1, &g);
        CHECK(g.verdict == SHENG_GPU_RESTART_ABORT_GX_NOT_READY);
        CHECK(g.gx_readable == 0);
        CHECK(g.keep_ifpc_active == 1);
        CHECK(g.restore_ifpc_on_fail == 0);
        CHECK(m.raw_gx_reads == 0u && m.raw_gx_writes == 0u);
    }

    /* 5. Non-IFPC, non-ACD mode with GX off/fenced -> ABORT_GX_NOT_READY, 0 GX MMIO, keep_ifpc_active=1 */
    {
        GuardMock m;
        m.ahb_fence_status = 1u;
        sheng_gpu_restart_gate_result g{};
        sheng_gpu_ifpc_evaluate_restart(&base, &m, /*ifpc_was_active=*/0, /*oob_wake_ok=*/1, /*live_gmu=*/0, &g);
        CHECK(g.verdict == SHENG_GPU_RESTART_ABORT_GX_NOT_READY);
        CHECK(g.gx_readable == 0);
        CHECK(g.keep_ifpc_active == 1);
        CHECK(g.restore_ifpc_on_fail == 0);
    }

    /* 6. Non-IFPC, non-ACD mode with GX awake & clean -> ALLOW_SW_RESET, restore_ifpc_on_fail still 0 */
    {
        GuardMock m;
        sheng_gpu_restart_gate_result g{};
        sheng_gpu_ifpc_evaluate_restart(&base, &m, /*ifpc_was_active=*/0, /*oob_wake_ok=*/1, /*live_gmu=*/0, &g);
        CHECK(g.verdict == SHENG_GPU_RESTART_ALLOW_SW_RESET);
        CHECK(g.gx_readable == 1);
        CHECK(g.keep_ifpc_active == 0);
        CHECK(g.restore_ifpc_on_fail == 0);
    }
}

static void testGuardedMmioWhenIfpcInactive(void)
{
    const sheng_gpu_ifpc_ops base{gmReadGpu, gmWriteGpu, gmReadGmu, gmBarrier, gmDelayUs};

    /* 1. GX on + AHB clean + fence clear -> guarded read & write execute normally */
    {
        GuardMock m;
        uint32_t out = 0u;
        CHECK(sheng_gpu_ifpc_guarded_mmio(&base, &m, 0, 0x0210u, 0u, &out) == 0);
        CHECK(out == 0x74000210u && m.raw_gx_reads == 1u && m.raw_gx_writes == 0u);
        CHECK(sheng_gpu_ifpc_guarded_mmio(&base, &m, 1, 0x0807u, 0x20u, nullptr) == 0);
        CHECK(m.raw_gx_writes == 1u && m.last_gx_reg == 0x0807u && m.last_gx_val == 0x20u);
    }

    /* 2. GX power collapsed while gIfpc.active == 0 -> fail closed, ZERO raw GX MMIO */
    {
        GuardMock m;
        m.gx_status = 1u;
        uint32_t out = 0xbeefu;
        CHECK(sheng_gpu_ifpc_guarded_mmio(&base, &m, 0, 0x0210u, 0u, &out) == -3);
        CHECK(out == 0u && m.raw_gx_reads == 0u);
        CHECK(sheng_gpu_ifpc_guarded_mmio(&base, &m, 1, 0x0807u, 0x20u, nullptr) == -3);
        CHECK(m.raw_gx_writes == 0u);
    }

    /* 3. Historical sticky AHB fence status (0x23b13 != 0) with GX live & fence_ctrl == 0 MUST NOT
     *    permanently poison guarded MMIO (e.g. preemptWrite retry or boot-time sticky bit) */
    {
        GuardMock m;
        m.ahb_fence_status = 2u;
        m.allow_sticky_ahb_status = true;
        uint32_t out = 0u;
        CHECK(sheng_gpu_ifpc_guarded_mmio(&base, &m, 0, 0x0210u, 0u, &out) == 0);
        CHECK(out == 0x74000210u && m.raw_gx_reads == 1u);
        CHECK(sheng_gpu_ifpc_guarded_mmio(&base, &m, 1, 0x0807u, 0x20u, nullptr) == 0);
        CHECK(m.raw_gx_writes == 1u);
    }

    /* 4. AO AHB fence ctrl stuck non-zero (0x23b10 != 0) -> fail closed, ZERO raw GX MMIO */
    {
        GuardMock m;
        m.fence_ctrl_final = 2u;
        uint32_t out = 0xbeefu;
        CHECK(sheng_gpu_ifpc_guarded_mmio(&base, &m, 0, 0x0210u, 0u, &out) == -3);
        CHECK(out == 0u && m.raw_gx_reads == 0u && m.delay_us == 100u);
        CHECK(sheng_gpu_ifpc_guarded_mmio(&base, &m, 1, 0x0807u, 0x20u, nullptr) == -3);
        CHECK(m.raw_gx_writes == 0u);
    }
}

int main(void)
{
    testTableMatchesPinnedAdreno740();
    testPackPwrupLayout();
    testFencedWrite();
    testIrqPollFence();
    testLoadKeepalivePolicy();
    testKeepaliveRefcountAndIrqNesting();
    testKeepaliveSmpConcurrency();
    testFencedReadAndNonWptrWrite();
    testGpuRestartSafetyGate();
    testGuardedMmioWhenIfpcInactive();
    printf("gpu_ifpc_host: %u checks PASS\n", gChecks);
    return 0;
}
