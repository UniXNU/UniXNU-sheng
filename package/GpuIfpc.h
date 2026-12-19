/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_GPU_IFPC_H
#define SHENG_GPU_IFPC_H

#include <stddef.h>
#include <stdint.h>

/* Adreno 740 (0x43050a01, "C510v2") Inter-Frame Power Collapse (IFPC) protocol
 * and power-up restore register list, derived verbatim from the pinned
 * ianchb/sm8550-mainline @ 42f3b40c702abbc37c3a04c95af008cd283aeaf3 sources:
 *   - drivers/gpu/drm/msm/adreno/a6xx_catalog.c: a750_ifpc_reglist_regs (used
 *     by 0x43050a01), a7xx_pwrup_reglist_regs, a7xx_dyn_pwrup_reglist_regs
 *   - drivers/gpu/drm/msm/adreno/a6xx_gpu.c: fenced_write(), a7xx_patch_pwrup_reglist(),
 *     irq_poll_fence(), a6xx_irq(), a6xx_hw_init()
 *   - drivers/gpu/drm/msm/adreno/a6xx_gmu.c: a6xx_gmu_oob_bits[GMU_OOB_GPU_SET]
 *   - drivers/gpu/drm/msm/registers/adreno/{a6xx.xml,a6xx_gmu.xml} (A7XX) */

#define SHENG_A740_IFPC_REG_COUNT 58u
#define SHENG_A740_PWRUP_REG_COUNT 16u
#define SHENG_A740_DYN_REG_COUNT 2u
#define SHENG_A740_PWRUP_HEADER_BYTES 16u
#define SHENG_A740_PWRUP_TOTAL_BYTES \
    (SHENG_A740_PWRUP_HEADER_BYTES + \
     (SHENG_A740_IFPC_REG_COUNT + SHENG_A740_PWRUP_REG_COUNT) * 8u + \
     SHENG_A740_DYN_REG_COUNT * 12u)

/* GPU register dword offsets (a6xx.xml, A7XX variants). */
#define SHENG_A740_REG_CP_APERTURE_CNTL_HOST 0x00000a00u
#define SHENG_A740_REG_GRAS_NC_MODE_CNTL 0x00008602u
#define SHENG_A740_REG_RB_GMEM_SAVE_RESTORE 0x00008e50u
#define SHENG_A740_PIPE_NONE 0u
#define SHENG_A740_PIPE_BR (1u << 12)
#define SHENG_A740_PIPE_BV (2u << 12)

/* GMU core register dword offsets (a6xx_gmu.xml, A6XX-A7XX). */
#define SHENG_GMU_REG_KEEPALIVE 0x1f8c3u
#define SHENG_GMU_REG_GX_STATUS 0x1f8d0u
#define SHENG_GMU_REG_AO_AHB_FENCE_CTRL 0x23b10u
#define SHENG_GMU_REG_AHB_FENCE_STATUS 0x23b13u
#define SHENG_GMU_REG_AHB_FENCE_STATUS_CLR 0x23b14u
#define SHENG_GMU_GX_OFF_MASK 0x3u
#define SHENG_GMU_AHB_FENCE_DROP_MASK 0x3u
#define SHENG_GMU_OOB_GPU_SET_REQ (1u << 30)
#define SHENG_GMU_OOB_GPU_SET_ACK (1u << 31)
#define SHENG_GMU_OOB_GPU_SET_CLR (1u << 31)

#ifdef __APPLE__
#define SHENG_IFPC_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_IFPC_RO_CONST
#endif
/* a750_ifpc_reglist_regs[] (58 dwords, assigned to 0x43050a01 in a6xx_catalog.c). */
static const uint32_t ShengA740IfpcRegs[SHENG_A740_IFPC_REG_COUNT] SHENG_IFPC_RO_CONST = {
    0x0000b608u, 0x0000b609u, 0x0000b60au, 0x0000b60bu, 0x0000b60cu, /* TPL1_BICUBIC_WEIGHTS_TABLE(0..4) */
    0x00000500u, /* RBBM_PERFCTR_CNTL */
    0x0000b604u, /* TPL1_NC_MODE_CNTL */
    0x0000ae02u, /* SP_NC_MODE_CNTL */
    0x00000843u, /* CP_DBG_ECO_CNTL */
    0x0000084fu, /* CP_PROTECT_CNTL */
    /* CP_PROTECT(0..47) */
    0x00000850u, 0x00000851u, 0x00000852u, 0x00000853u, 0x00000854u, 0x00000855u, 0x00000856u, 0x00000857u,
    0x00000858u, 0x00000859u, 0x0000085au, 0x0000085bu, 0x0000085cu, 0x0000085du, 0x0000085eu, 0x0000085fu,
    0x00000860u, 0x00000861u, 0x00000862u, 0x00000863u, 0x00000864u, 0x00000865u, 0x00000866u, 0x00000867u,
    0x00000868u, 0x00000869u, 0x0000086au, 0x0000086bu, 0x0000086cu, 0x0000086du, 0x0000086eu, 0x0000086fu,
    0x00000870u, 0x00000871u, 0x00000872u, 0x00000873u, 0x00000874u, 0x00000875u, 0x00000876u, 0x00000877u,
    0x00000878u, 0x00000879u, 0x0000087au, 0x0000087bu, 0x0000087cu, 0x0000087du, 0x0000087eu, 0x0000087fu,
};

/* a7xx_pwrup_reglist_regs[] (16 dwords, matches Adreno740/NativeAdrenoPwrupRegs.h). */
static const uint32_t ShengA740PwrupRegs[SHENG_A740_PWRUP_REG_COUNT] SHENG_IFPC_RO_CONST = {
    0x00000e09u, 0x00000e0au, /* UCHE_TRAP_BASE lo/hi */
    0x00000e07u, 0x00000e08u, /* UCHE_WRITE_THRU_BASE lo/hi */
    0x00000e0bu, 0x00000e0cu, /* UCHE_GMEM_RANGE_MIN lo/hi */
    0x00000e0du, 0x00000e0eu, /* UCHE_GMEM_RANGE_MAX lo/hi */
    0x00000e17u,              /* UCHE_CACHE_WAYS */
    0x00000e01u,              /* UCHE_MODE_CNTL */
    0x00008e08u,              /* RB_NC_MODE_CNTL */
    0x00008e28u,              /* RB_CMP_DBG_ECO_CNTL */
    0x00008e50u,              /* RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE */
    0x00000e3au,              /* UCHE_GBIF_GX_CONFIG */
    0x00000e19u,              /* UCHE_CLIENT_PF */
    0x0000b602u,              /* TPL1_DBG_ECO_CNTL1 */
};

struct sheng_gpu_ifpc_ops {
    int (*read_gpu)(void *cookie, uint32_t reg, uint32_t *value);
    int (*write_gpu)(void *cookie, uint32_t reg, uint32_t value);
    int (*read_gmu)(void *cookie, uint32_t gmu_dword, uint32_t *value);
    void (*barrier)(void *cookie);
    void (*delay_us)(void *cookie, uint32_t us);
};

/* Pack the A740 CP_ME_INIT power-up register list (ifpc=58, preemption=16, dynamic=2).
 * Matches Linux a7xx_patch_pwrup_reglist() and Adreno740 NativeAdrenoPwrupList::pack().
 * Returns 0 on success, -1 on invalid argument/capacity, -2 on MMIO I/O failure. */
static inline int sheng_gpu_ifpc_build_pwrup(
    int (*read_gpu)(void *, uint32_t, uint32_t *),
    int (*write_gpu)(void *, uint32_t, uint32_t),
    void *cookie,
    uint8_t *out,
    size_t capacity,
    size_t *written)
{
    if (!read_gpu || !write_gpu || !out || !written) return -1;
    *written = 0;
    if (capacity < SHENG_A740_PWRUP_TOTAL_BYTES) return -1;

    uint32_t ifpc_vals[SHENG_A740_IFPC_REG_COUNT];
    for (uint32_t i = 0; i < SHENG_A740_IFPC_REG_COUNT; ++i) {
        ifpc_vals[i] = 0;
        if (read_gpu(cookie, ShengA740IfpcRegs[i], &ifpc_vals[i]) != 0) return -2;
    }

    uint32_t pwrup_vals[SHENG_A740_PWRUP_REG_COUNT];
    for (uint32_t i = 0; i < SHENG_A740_PWRUP_REG_COUNT; ++i) {
        pwrup_vals[i] = 0;
        if (read_gpu(cookie, ShengA740PwrupRegs[i], &pwrup_vals[i]) != 0) return -2;
    }

    const uint32_t pipes[SHENG_A740_DYN_REG_COUNT] = {SHENG_A740_PIPE_BR, SHENG_A740_PIPE_BV};
    uint32_t dyn_vals[SHENG_A740_DYN_REG_COUNT];
    for (uint32_t p = 0; p < SHENG_A740_DYN_REG_COUNT; ++p) {
        dyn_vals[p] = 0;
        if (write_gpu(cookie, SHENG_A740_REG_CP_APERTURE_CNTL_HOST, pipes[p]) != 0 ||
            read_gpu(cookie, SHENG_A740_REG_GRAS_NC_MODE_CNTL, &dyn_vals[p]) != 0) {
            (void)write_gpu(cookie, SHENG_A740_REG_CP_APERTURE_CNTL_HOST, SHENG_A740_PIPE_NONE);
            return -2;
        }
    }
    if (write_gpu(cookie, SHENG_A740_REG_CP_APERTURE_CNTL_HOST, SHENG_A740_PIPE_NONE) != 0) return -2;

    for (size_t b = 0; b < SHENG_A740_PWRUP_HEADER_BYTES; ++b) out[b] = 0;
    out[12] = (uint8_t)SHENG_A740_IFPC_REG_COUNT;
    out[13] = (uint8_t)SHENG_A740_PWRUP_REG_COUNT;
    out[14] = (uint8_t)(SHENG_A740_DYN_REG_COUNT & 0xffu);
    out[15] = (uint8_t)((SHENG_A740_DYN_REG_COUNT >> 8) & 0xffu);

    uint32_t *cursor = (uint32_t *)(void *)(out + SHENG_A740_PWRUP_HEADER_BYTES);
    for (uint32_t i = 0; i < SHENG_A740_IFPC_REG_COUNT; ++i) {
        *cursor++ = ShengA740IfpcRegs[i];
        *cursor++ = ifpc_vals[i];
    }
    for (uint32_t i = 0; i < SHENG_A740_PWRUP_REG_COUNT; ++i) {
        *cursor++ = ShengA740PwrupRegs[i];
        *cursor++ = pwrup_vals[i];
    }
    for (uint32_t p = 0; p < SHENG_A740_DYN_REG_COUNT; ++p) {
        *cursor++ = pipes[p];
        *cursor++ = SHENG_A740_REG_GRAS_NC_MODE_CNTL;
        *cursor++ = dyn_vals[p];
    }
    *written = SHENG_A740_PWRUP_TOTAL_BYTES;
    return 0;
}

/* Mainline Linux a6xx_gpu.c fenced_write(): writes a fenced GPU register (e.g. CP_RB_WPTR with
 * mask=BIT(0)) and polls GMU_AHB_FENCE_STATUS across two 1 ms windows (100 x 10 us each),
 * re-issuing the write whenever the drop bit is set while GMU wakes GX out of IFPC. */
static inline int sheng_gpu_ifpc_fenced_write(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie,
    uint32_t reg,
    uint32_t value,
    uint32_t drop_mask,
    uint32_t *retries_out)
{
    uint32_t retries = 0;
    if (retries_out) *retries_out = 0;
    if (!ops || !ops->write_gpu || !ops->read_gmu || !ops->barrier || !ops->delay_us || !drop_mask) return -1;

    for (unsigned round = 0; round < 2u; ++round) {
        if (ops->write_gpu(cookie, reg, value) != 0) {
            if (retries_out) *retries_out = retries;
            return -2;
        }
        ops->barrier(cookie);
        for (unsigned poll = 0; poll < 100u; ++poll) {
            uint32_t status = 0;
            if (ops->read_gmu(cookie, SHENG_GMU_REG_AHB_FENCE_STATUS, &status) != 0) {
                if (retries_out) *retries_out = retries;
                return -2;
            }
            if ((status & drop_mask) == 0u) {
                if (retries_out) *retries_out = retries;
                return 0;
            }
            ++retries;
            ops->delay_us(cookie, 10u);
            if (poll + 1u < 100u) {
                if (ops->write_gpu(cookie, reg, value) != 0) {
                    if (retries_out) *retries_out = retries;
                    return -2;
                }
                ops->barrier(cookie);
            }
        }
    }
    if (retries_out) *retries_out = retries;
    return -3;
}

/* Mainline Linux a6xx_gpu.c irq_poll_fence(): after asserting GMU_GMU_PWR_COL_KEEPALIVE=1,
 * wait up to 100 us (1 us steps) for GMU_AO_AHB_FENCE_CTRL to read 0 before touching GX MMIO. */
static inline int sheng_gpu_ifpc_irq_poll_fence(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie)
{
    if (!ops || !ops->read_gmu || !ops->delay_us) return -1;
    for (unsigned poll = 0; poll < 100u; ++poll) {
        uint32_t ctrl = 0;
        if (ops->read_gmu(cookie, SHENG_GMU_REG_AO_AHB_FENCE_CTRL, &ctrl) != 0) return -2;
        if (ctrl == 0u) return 0;
        ops->delay_us(cookie, 1u);
    }
    return -3;
}

/* Load-gated IFPC keepalive thresholds: pause IFPC (hold GMU_OOB_GPU_SET and bypass
 * fenced CP_RB_WPTR writes) during active 3D rendering so the 300 us GMU IFPC hysteresis
 * does not collapse/restore GX between back-to-back submits, and release OOB once idle
 * at floor for >= 200 ms or immediately on panel_off. */
#define SHENG_GPU_IFPC_PAUSE_LEVEL 5u
#define SHENG_GPU_IFPC_PAUSE_BUSY_PM 250u
#define SHENG_GPU_IFPC_RESUME_BUSY_PM 100u
#define SHENG_GPU_IFPC_RESUME_QUIET_NS 200000000ull

static inline int sheng_gpu_ifpc_should_pause(
    unsigned cur_level,
    unsigned floor_level,
    uint32_t busy_pm,
    int active_render,
    int panel_off,
    uint64_t quiet_ns,
    int currently_paused)
{
    if (panel_off) return 0;
    if (!currently_paused) {
        return (active_render || cur_level >= SHENG_GPU_IFPC_PAUSE_LEVEL ||
                busy_pm >= SHENG_GPU_IFPC_PAUSE_BUSY_PM) ? 1 : 0;
    }
    if (!active_render && cur_level <= floor_level &&
        busy_pm < SHENG_GPU_IFPC_RESUME_BUSY_PM &&
        quiet_ns >= SHENG_GPU_IFPC_RESUME_QUIET_NS) {
        return 0;
    }
    return 1;
}

/* Packed 32-bit IRQ-safe spinlock + refcount for SHENG_GMU_REG_KEEPALIVE (0x1f8c3).
 * Bit 31: spinlock bit (must always be acquired with local IRQs disabled).
 * Bits 0..30: active keepalive holder count.
 * All 0->1 and 1->0 writes to SHENG_GMU_REG_KEEPALIVE are strictly serialized under this lock
 * so hard IRQ (gpuIrq) and thread contexts (logFaultIrq, ringRead, ringWrite, ifpcResumeFromLoad)
 * cannot drop KEEPALIVE while another holder still relies on GX staying awake. */
typedef struct sheng_gpu_ifpc_keepalive {
    uint32_t lock_and_ref;
} sheng_gpu_ifpc_keepalive_t;

#define SHENG_GPU_IFPC_KA_LOCK_BIT 0x80000000u
#define SHENG_GPU_IFPC_KA_REF_MASK 0x7fffffffu

struct sheng_gpu_ifpc_guard_ops {
    const struct sheng_gpu_ifpc_ops *base;
    int (*write_gmu)(void *cookie, uint32_t gmu_dword, uint32_t value);
    uint32_t (*irq_disable)(void *cookie);
    void (*irq_restore)(void *cookie, uint32_t irq_state);
    /* Optional thread-context OOB wake hooks (NULL in hard IRQ context).
     * oob_acquire returns 0 on success and sets *did_set_oob to 1 if it asserted OOB_GPU_SET
     * (or 0 if OOB was already held / IFPC paused). Non-zero on wake failure. */
    int (*oob_acquire)(void *cookie, int *did_set_oob);
    void (*oob_release)(void *cookie, int did_set_oob);
};

static inline void sheng_gpu_ifpc_cpu_relax(void)
{
#if defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("pause" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static inline uint32_t sheng_gpu_ifpc_keepalive_refcount(const sheng_gpu_ifpc_keepalive_t *ka)
{
    if (!ka) return 0u;
    return __atomic_load_n(&ka->lock_and_ref, __ATOMIC_ACQUIRE) & SHENG_GPU_IFPC_KA_REF_MASK;
}

static inline uint32_t sheng_gpu_ifpc_ka_lock(
    sheng_gpu_ifpc_keepalive_t *ka,
    uint32_t (*irq_disable)(void *),
    void *cookie)
{
    const uint32_t irq_state = irq_disable ? irq_disable(cookie) : 0u;
    for (;;) {
        uint32_t cur = __atomic_load_n(&ka->lock_and_ref, __ATOMIC_RELAXED);
        if ((cur & SHENG_GPU_IFPC_KA_LOCK_BIT) == 0u) {
            if (__atomic_compare_exchange_n(
                    &ka->lock_and_ref, &cur, cur | SHENG_GPU_IFPC_KA_LOCK_BIT,
                    0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                break;
            }
        }
        sheng_gpu_ifpc_cpu_relax();
    }
    return irq_state;
}

static inline void sheng_gpu_ifpc_ka_unlock(
    sheng_gpu_ifpc_keepalive_t *ka,
    uint32_t new_ref,
    void (*irq_restore)(void *, uint32_t),
    void *cookie,
    uint32_t irq_state)
{
    __atomic_store_n(&ka->lock_and_ref, new_ref & SHENG_GPU_IFPC_KA_REF_MASK, __ATOMIC_RELEASE);
    if (irq_restore) irq_restore(cookie, irq_state);
}

static inline int sheng_gpu_ifpc_keepalive_acquire(
    const struct sheng_gpu_ifpc_guard_ops *ops,
    void *cookie,
    sheng_gpu_ifpc_keepalive_t *ka)
{
    if (!ops || !ops->base || !ops->base->barrier || !ops->write_gmu || !ka) return -1;
    const uint32_t irq_state = sheng_gpu_ifpc_ka_lock(ka, ops->irq_disable, cookie);
    const uint32_t ref = __atomic_load_n(&ka->lock_and_ref, __ATOMIC_RELAXED) & SHENG_GPU_IFPC_KA_REF_MASK;
    if (ref >= SHENG_GPU_IFPC_KA_REF_MASK) {
        sheng_gpu_ifpc_ka_unlock(ka, ref, ops->irq_restore, cookie, irq_state);
        return -1;
    }
    if (ref == 0u) {
        if (ops->write_gmu(cookie, SHENG_GMU_REG_KEEPALIVE, 1u) != 0) {
            sheng_gpu_ifpc_ka_unlock(ka, 0u, ops->irq_restore, cookie, irq_state);
            return -2;
        }
        ops->base->barrier(cookie);
    }
    sheng_gpu_ifpc_ka_unlock(ka, ref + 1u, ops->irq_restore, cookie, irq_state);
    return 0;
}

static inline int sheng_gpu_ifpc_keepalive_release(
    const struct sheng_gpu_ifpc_guard_ops *ops,
    void *cookie,
    sheng_gpu_ifpc_keepalive_t *ka)
{
    if (!ops || !ops->base || !ops->base->barrier || !ops->write_gmu || !ka) return -1;
    const uint32_t irq_state = sheng_gpu_ifpc_ka_lock(ka, ops->irq_disable, cookie);
    const uint32_t ref = __atomic_load_n(&ka->lock_and_ref, __ATOMIC_RELAXED) & SHENG_GPU_IFPC_KA_REF_MASK;
    if (ref == 0u) {
        sheng_gpu_ifpc_ka_unlock(ka, 0u, ops->irq_restore, cookie, irq_state);
        return -1;
    }
    const uint32_t next_ref = ref - 1u;
    int rc = 0;
    if (next_ref == 0u) {
        if (ops->write_gmu(cookie, SHENG_GMU_REG_KEEPALIVE, 0u) != 0) {
            rc = -2;
        } else {
            ops->base->barrier(cookie);
        }
    }
    sheng_gpu_ifpc_ka_unlock(ka, next_ref, ops->irq_restore, cookie, irq_state);
    return rc;
}

/* Clear SHENG_GMU_REG_KEEPALIVE only when no active holder holds a refcount.
 * Returns 0 if cleared, 1 if skipped because refcount > 0, <0 on error. */
static inline int sheng_gpu_ifpc_keepalive_clear_if_idle(
    const struct sheng_gpu_ifpc_guard_ops *ops,
    void *cookie,
    sheng_gpu_ifpc_keepalive_t *ka)
{
    if (!ops || !ops->base || !ops->base->barrier || !ops->write_gmu || !ka) return -1;
    const uint32_t irq_state = sheng_gpu_ifpc_ka_lock(ka, ops->irq_disable, cookie);
    const uint32_t ref = __atomic_load_n(&ka->lock_and_ref, __ATOMIC_RELAXED) & SHENG_GPU_IFPC_KA_REF_MASK;
    int rc = 1;
    if (ref == 0u) {
        if (ops->write_gmu(cookie, SHENG_GMU_REG_KEEPALIVE, 0u) != 0) {
            rc = -2;
        } else {
            ops->base->barrier(cookie);
            rc = 0;
        }
    }
    sheng_gpu_ifpc_ka_unlock(ka, ref, ops->irq_restore, cookie, irq_state);
    return rc;
}

/* Verify GX is powered, clocked, unfenced, and clean for non-WPTR GX MMIO access:
 *   1) GMU_AO_AHB_FENCE_CTRL (0x23b10) polls to 0 within 100 us
 *   2) GMU_SPTPRAC_PWR_CLK_STATUS (0x1f8d0) bits [1:0] == 0 (GX GDSC + clock on)
 *   3) GMU_AHB_FENCE_STATUS (0x23b13) bits [1:0] == 0 (no dropped fence writes pending)
 * Returns 0 when safe for GX MMIO, <0 otherwise (never touches GX MMIO itself). */
static inline int sheng_gpu_ifpc_gx_ready(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie)
{
    if (!ops || !ops->read_gmu || !ops->delay_us) return -1;
    const int fence_rc = sheng_gpu_ifpc_irq_poll_fence(ops, cookie);
    if (fence_rc != 0) return fence_rc;
    uint32_t gx = SHENG_GMU_GX_OFF_MASK;
    if (ops->read_gmu(cookie, SHENG_GMU_REG_GX_STATUS, &gx) != 0) return -2;
    if ((gx & SHENG_GMU_GX_OFF_MASK) != 0u) return -3;
    uint32_t ahb = SHENG_GMU_AHB_FENCE_DROP_MASK;
    if (ops->read_gmu(cookie, SHENG_GMU_REG_AHB_FENCE_STATUS, &ahb) != 0) return -2;
    if ((ahb & SHENG_GMU_AHB_FENCE_DROP_MASK) != 0u) return -3;
    return 0;
}

/* Verify LIVE GX power/clock and live AO AHB fence status (AO GMU registers only):
 *   1) GMU_AO_AHB_FENCE_CTRL (0x23b10) polls to 0 within 100 us (AHB currently unfenced)
 *   2) GMU_SPTPRAC_PWR_CLK_STATUS (0x1f8d0) bits [1:0] == 0 (GX GDSC + clock currently on)
 * Deliberately ignores sticky historical drop bits in GMU_AHB_FENCE_STATUS (0x23b13) so a
 * single prior dropped write (e.g. during preemption retry or cold boot) cannot permanently
 * poison ringRead()/ringWrite()/gpuIrq() while GX is live and AHB is unfenced. */
static inline int sheng_gpu_ifpc_gx_live_ready(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie)
{
    if (!ops || !ops->read_gmu || !ops->delay_us) return -1;
    const int fence_rc = sheng_gpu_ifpc_irq_poll_fence(ops, cookie);
    if (fence_rc != 0) return fence_rc;
    uint32_t gx = SHENG_GMU_GX_OFF_MASK;
    if (ops->read_gmu(cookie, SHENG_GMU_REG_GX_STATUS, &gx) != 0) return -2;
    if ((gx & SHENG_GMU_GX_OFF_MASK) != 0u) return -3;
    return 0;
}

/* Fail-closed GX MMIO helper when IFPC is inactive or load-paused (gIfpc.active == 0):
 * verifies live GMU_AO_AHB_FENCE_CTRL == 0 and GX power/clock on via AO GMU registers
 * before touching any GX register so a hung/fenced GX bus never stalls a CPU core on AHB. */
static inline int sheng_gpu_ifpc_guarded_mmio(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie,
    int is_write,
    uint32_t reg,
    uint32_t write_val,
    uint32_t *read_out)
{
    if (read_out) *read_out = 0u;
    if (!ops || !ops->read_gmu || !ops->barrier || !ops->delay_us) return -1;
    if (is_write ? !ops->write_gpu : (!ops->read_gpu || !read_out)) return -1;
    const int ready_rc = sheng_gpu_ifpc_gx_live_ready(ops, cookie);
    if (ready_rc != 0) return ready_rc;
    if (is_write) {
        if (ops->write_gpu(cookie, reg, write_val) != 0) return -2;
        ops->barrier(cookie);
        return 0;
    }
    if (ops->read_gpu(cookie, reg, read_out) != 0) {
        *read_out = 0u;
        return -2;
    }
    return 0;
}

/* Shared IFPC-safe non-WPTR GX MMIO helper: holds refcounted GMU KEEPALIVE, checks AHB fence +
 * GX power/clock readiness, optionally wakes GX via OOB_GPU_SET if collapsed in IFPC, and fails
 * closed (ZERO raw GX MMIO access, *read_out = 0, returns <0) if GX cannot be woken cleanly. */
static inline int sheng_gpu_ifpc_fenced_mmio(
    const struct sheng_gpu_ifpc_guard_ops *ops,
    void *cookie,
    sheng_gpu_ifpc_keepalive_t *ka,
    int is_write,
    uint32_t reg,
    uint32_t write_val,
    uint32_t *read_out)
{
    if (read_out) *read_out = 0u;
    if (!ops || !ops->base || !ops->base->read_gmu || !ops->base->barrier ||
        !ops->base->delay_us || !ops->write_gmu || !ka) {
        return -1;
    }
    if (is_write ? !ops->base->write_gpu : (!ops->base->read_gpu || !read_out)) return -1;

    int rc = sheng_gpu_ifpc_keepalive_acquire(ops, cookie, ka);
    if (rc != 0) return rc;

    int oob_held = 0;
    int did_set_oob = 0;
    for (unsigned attempt = 0; attempt < 2u; ++attempt) {
        rc = sheng_gpu_ifpc_gx_ready(ops->base, cookie);
        if (rc == 0 || attempt != 0u || !ops->oob_acquire) break;
        if (ops->oob_acquire(cookie, &did_set_oob) != 0) break;
        oob_held = 1;
    }
    if (rc == 0) {
        if (is_write) {
            if (ops->base->write_gpu(cookie, reg, write_val) != 0) rc = -2;
            else ops->base->barrier(cookie);
        } else {
            if (ops->base->read_gpu(cookie, reg, read_out) != 0) {
                *read_out = 0u;
                rc = -2;
            }
        }
    }
    if (oob_held && ops->oob_release) ops->oob_release(cookie, did_set_oob);
    (void)sheng_gpu_ifpc_keepalive_release(ops, cookie, ka);
    return rc;
}

/* IFPC-safe GX register read (fails closed with *value_out = 0 and returns <0 on wake failure). */
static inline int sheng_gpu_ifpc_fenced_read(
    const struct sheng_gpu_ifpc_guard_ops *ops,
    void *cookie,
    sheng_gpu_ifpc_keepalive_t *ka,
    uint32_t reg,
    uint32_t *value_out)
{
    return sheng_gpu_ifpc_fenced_mmio(ops, cookie, ka, 0, reg, 0u, value_out);
}

/* IFPC-safe non-WPTR GX register write (skips write and returns <0 on wake failure). */
static inline int sheng_gpu_ifpc_fenced_reg_write(
    const struct sheng_gpu_ifpc_guard_ops *ops,
    void *cookie,
    sheng_gpu_ifpc_keepalive_t *ka,
    uint32_t reg,
    uint32_t value)
{
    return sheng_gpu_ifpc_fenced_mmio(ops, cookie, ka, 1, reg, value, NULL);
}

/* Safety gate for gpuRestart() before touching GX registers or A740_RBBM_SW_RESET_CMD:
 *   - Never touch GX MMIO if OOB_GPU_SET wake failed or if GX/AHB is not cleanly ready.
 *   - Never fire A740_RBBM_SW_RESET_CMD underneath live GMU firmware with IFPC or ACD enabled
 *     (ShengGmu has no GMU stop/warm-boot path, and AOSS has lowered GX droop margin under ACD;
 *     soft-resetting GX beneath live GMU+IFPC/ACD triggers an instant SM8550 hardware reset).
 *   - Never restore IFPC on a failed recovery. */
enum sheng_gpu_restart_verdict {
    SHENG_GPU_RESTART_ALLOW_SW_RESET = 0,
    SHENG_GPU_RESTART_ABORT_OOB_FAILED = 1,
    SHENG_GPU_RESTART_ABORT_GX_NOT_READY = 2,
    SHENG_GPU_RESTART_FAIL_CLOSED_GMU = 3,
};

struct sheng_gpu_restart_gate_result {
    enum sheng_gpu_restart_verdict verdict;
    int gx_readable;
    int keep_ifpc_active;
    int restore_ifpc_on_fail;
    uint32_t gx_status;
    uint32_t ahb_status;
    uint32_t fence_ctrl;
};

static inline void sheng_gpu_ifpc_evaluate_restart(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie,
    int ifpc_was_active,
    int oob_wake_ok,
    int live_gmu_ifpc_or_acd,
    struct sheng_gpu_restart_gate_result *out)
{
    if (!out) return;
    out->verdict = SHENG_GPU_RESTART_ABORT_GX_NOT_READY;
    out->gx_readable = 0;
    out->keep_ifpc_active = ifpc_was_active ? 1 : 0;
    out->restore_ifpc_on_fail = 0;
    out->gx_status = 0xdeadbeefu;
    out->ahb_status = 0xdeadbeefu;
    out->fence_ctrl = 0xdeadbeefu;

    if (ops && ops->read_gmu) {
        (void)ops->read_gmu(cookie, SHENG_GMU_REG_GX_STATUS, &out->gx_status);
        (void)ops->read_gmu(cookie, SHENG_GMU_REG_AHB_FENCE_STATUS, &out->ahb_status);
        (void)ops->read_gmu(cookie, SHENG_GMU_REG_AO_AHB_FENCE_CTRL, &out->fence_ctrl);
    }

    if (ifpc_was_active && !oob_wake_ok) {
        out->verdict = SHENG_GPU_RESTART_ABORT_OOB_FAILED;
        out->gx_readable = 0;
        out->keep_ifpc_active = 1;
        return;
    }

    const int ready = (sheng_gpu_ifpc_gx_ready(ops, cookie) == 0);
    if (ops && ops->read_gmu) {
        (void)ops->read_gmu(cookie, SHENG_GMU_REG_GX_STATUS, &out->gx_status);
        (void)ops->read_gmu(cookie, SHENG_GMU_REG_AHB_FENCE_STATUS, &out->ahb_status);
        (void)ops->read_gmu(cookie, SHENG_GMU_REG_AO_AHB_FENCE_CTRL, &out->fence_ctrl);
    }
    if (!ready) {
        out->verdict = SHENG_GPU_RESTART_ABORT_GX_NOT_READY;
        out->gx_readable = 0;
        out->keep_ifpc_active = 1;
        return;
    }

    out->gx_readable = 1;
    out->keep_ifpc_active = 0;
    out->verdict = live_gmu_ifpc_or_acd
        ? SHENG_GPU_RESTART_FAIL_CLOSED_GMU
        : SHENG_GPU_RESTART_ALLOW_SW_RESET;
}

#endif /* SHENG_GPU_IFPC_H */
