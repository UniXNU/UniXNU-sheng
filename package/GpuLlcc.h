/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM8550 (Kalama) Adreno 740 GPU LLCC system-cache activation & GBIF routing helper.
 *
 * Verified against mainline Linux v7.0.14:
 *   - arch/arm64/boot/dts/qcom/sm8550.dtsi (system-cache-controller@25000000:
 *     4 banks at 0x25000000 + i * 0x200000, broadcast at 0x25800000)
 *   - drivers/soc/qcom/llcc-qcom.c (sm8550_data + llcc_v2_1_reg_offset:
 *     COMMON_HW_INFO=0x34000, COMMON_STATUS0=0x3400c, LLCC v4.1..v5.x register map;
 *     SCID 9 LLCC_GPU = 3096 KiB, priority=1, bonus_ways=0xffffff,
 *     write_scid_en=true [0x21f20], write_scid_cacheable_en=true [0x21f2c];
 *     SCID 11 LLCC_GPUHTW = 512 KiB, priority=1, fixed_size=true, bonus_ways=0xffffff)
 *   - drivers/gpu/drm/msm/adreno/a6xx_gpu.c (a7xx_llc_activate:
 *     GBIF_SCACHE_CNTL1 [0x3c02] = scid * 0x02108421,
 *     GBIF_SCACHE_CNTL0 [0x3c01] = (scid << 10) | BIT(8);
 *     SCID 11 HTW slice activated without extra GBIF/SMMU write on QSMMUv500/MMU-500).
 *
 * Pure freestanding C11/C++17 logic shared verbatim by GpuPowerProbe.cpp and host ASan/UBSan tests. */
#ifndef SHENG_GPU_LLCC_H
#define SHENG_GPU_LLCC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __APPLE__
#define SHENG_LLCC_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_LLCC_RO_CONST
#endif

enum {
    SHENG_LLCC_BASE             = 0x25000000u,
    SHENG_LLCC_BANK_STRIDE      = 0x00200000u,
    SHENG_LLCC_BROADCAST        = 0x25800000u,
    SHENG_LLCC_BANKS            = 4u,
    SHENG_LLCC_COMMON_OFF       = 0x00034000u,
    SHENG_LLCC_CFG_OFF          = 0x00021000u,
    SHENG_LLCC_ACT_STRIDE       = 0x00001000u,
    SHENG_LLCC_VERSION_MIN      = 0x04010000u, /* LLCC_VERSION_4_1_0_0 (SM8550) */
    SHENG_LLCC_VERSION_MAX_EXCL = 0x06000000u, /* LLCC_VERSION_6_0_0_0 uses v6 offsets */

    SHENG_LLCC_SLICE_GPU        = 9u,
    SHENG_LLCC_SLICE_GPUHTW     = 11u,
    SHENG_LLCC_GPU_CAP_KIB      = 3096u,
    SHENG_LLCC_HTW_CAP_KIB      = 512u,
    SHENG_LLCC_BONUS_WAYS       = 0x00ffffffu,

    SHENG_LLCC_REG_WRSC_EN      = 0x00000f20u,
    SHENG_LLCC_REG_WRSC_CACH_EN = 0x00000f2cu,
    SHENG_LLCC_REG_VICT_PRIO    = 0x00000f30u,
    SHENG_LLCC_BITMAP_REG_COUNT = 11u,

    SHENG_A740_GBIF_SCACHE_CNTL0 = 0x00003c01u, /* dword offset in GPU register window */
    SHENG_A740_GBIF_SCACHE_CNTL1 = 0x00003c02u,
    SHENG_LLCC_ACT_POLL_US       = 100u,

    SHENG_LLCC_FAIL_SRC_BROADCAST = 4u,
    SHENG_LLCC_FAIL_SRC_GBIF      = 5u,

    SHENG_LLCC_TEL_ENABLED    = 0u,
    SHENG_LLCC_TEL_GPU_STAGE  = 1u,
    SHENG_LLCC_TEL_HTW_STAGE  = 2u,
    SHENG_LLCC_TEL_REPROGRAMS = 3u,
    SHENG_LLCC_TEL_VERSION    = 4u,
    SHENG_LLCC_TEL_BANKS      = 5u,
    SHENG_LLCC_TEL_GPU_BEFORE = 6u,
    SHENG_LLCC_TEL_GPU_AFTER  = 7u,
    SHENG_LLCC_TEL_HTW_BEFORE = 8u,
    SHENG_LLCC_TEL_HTW_AFTER  = 9u,
    SHENG_LLCC_TEL_ROUTE0     = 10u,
    SHENG_LLCC_TEL_ROUTE1     = 11u,
    SHENG_LLCC_TEL_FAIL_BANK  = 12u,
    SHENG_LLCC_TEL_FAIL_OFF   = 13u,
    SHENG_LLCC_TEL_FAIL_OBS   = 14u,
    SHENG_LLCC_TEL_RESERVED   = 15u,
    SHENG_LLCC_TEL_COUNT      = 16u
};

/* Per-SCID 32-bit bitmap register offsets within +0x21000 (llcc-qcom.c v4.1..v5.x). */
static const uint32_t sheng_llcc_bitmap_regs[SHENG_LLCC_BITMAP_REG_COUNT] SHENG_LLCC_RO_CONST = {
    0xf00u, /* LLCC_TRP_SCID_DIS_CAP_ALLOC */
    0xf0cu, /* LLCC_TRP_ALGO_CFG1 (stale_en) */
    0xf10u, /* LLCC_TRP_ALGO_CFG2 (stale_cap_en) */
    0xf14u, /* LLCC_TRP_ALGO_CFG3 (mru_uncap_en) */
    0xf18u, /* LLCC_TRP_ALGO_CFG4 (mru_rollover) */
    0xf1cu, /* LLCC_TRP_ALGO_CFG5 (alloc_oneway_en) */
    0xf20u, /* LLCC_TRP_WRSC_EN (write_scid_en) */
    0xf24u, /* LLCC_TRP_ALGO_CFG6 (ovcap_en) */
    0xf28u, /* LLCC_TRP_ALGO_CFG7 (ovcap_prio) */
    0xf30u, /* LLCC_TRP_ALGO_CFG8 (vict_prio) */
    0xf2cu  /* LLCC_TRP_WRSC_CACHEABLE_EN (write_scid_cacheable_en) */
};

typedef struct {
    unsigned stage;
    uint32_t version;
    uint32_t banks;
    uint32_t config;
    uint32_t ways;
    uint32_t before;
    uint32_t after;
    uint32_t route[2];
    uint32_t bank;
    uint32_t observed;
    uint32_t offset;
} ShengGpuLlccSliceState;

/* Hardware I/O callbacks for LLCC physical MMIO and GPU dword register space.
 * All read/write callbacks return 0 on success, non-zero on error/unmapped. */
typedef struct {
    void *cookie;
    int (*llcc_read32)(void *cookie, uint64_t phys, uint32_t *out);
    int (*llcc_write32)(void *cookie, uint64_t phys, uint32_t value);
    int (*gpu_read32)(void *cookie, uint32_t reg_dword, uint32_t *out);
    int (*gpu_write32)(void *cookie, uint32_t reg_dword, uint32_t value);
    void (*barrier)(void *cookie);
    void (*delay_us)(void *cookie, unsigned us);
} ShengGpuLlccIo;

static inline bool sheng_gpu_llcc_version_supported(uint32_t version, uint32_t banks)
{
    return version != UINT32_MAX &&
           version >= SHENG_LLCC_VERSION_MIN &&
           version < SHENG_LLCC_VERSION_MAX_EXCL &&
           banks == SHENG_LLCC_BANKS;
}

static inline uint32_t sheng_gpu_llcc_attr1(unsigned capacity_kib, bool fixed_size)
{
    const uint32_t lines_per_bank = (capacity_kib * 1024u) / SHENG_LLCC_BANKS / 64u;
    return (lines_per_bank << 16) | (1u << 4) | (fixed_size ? (1u << 3) : 0u);
}

static inline uint32_t sheng_gpu_llcc_gbif_route0(unsigned slice_id)
{
    return ((slice_id & 0x1fu) << 10) | (1u << 8);
}

static inline uint32_t sheng_gpu_llcc_gbif_route1(unsigned slice_id)
{
    return (slice_id & 0x1fu) * 0x02108421u;
}

static inline uint32_t sheng_gpu_llcc_bitmap_want(uint32_t reg_off, uint32_t original, unsigned slice_id, bool is_htw)
{
    const uint32_t bit = 1u << (slice_id & 31u);
    if (!is_htw && (reg_off == SHENG_LLCC_REG_WRSC_EN || reg_off == SHENG_LLCC_REG_WRSC_CACH_EN))
        return original | bit;
    return original & ~bit;
}

static inline void sheng_gpu_llcc_activate_slice(
    const ShengGpuLlccIo *io,
    ShengGpuLlccSliceState *s,
    unsigned slice_id,
    bool is_htw)
{
    if (!io || !s || !io->llcc_read32 || !io->llcc_write32 || !io->barrier || !io->delay_us)
        return;
    const unsigned cap_kib = is_htw ? SHENG_LLCC_HTW_CAP_KIB : SHENG_LLCC_GPU_CAP_KIB;
    const uint32_t attr = sheng_gpu_llcc_attr1(cap_kib, is_htw);
    s->stage = 1u;
    s->bank = 0u;
    s->offset = SHENG_LLCC_COMMON_OFF;
    s->observed = 0u;

    uint32_t status0 = 0u;
    if (io->llcc_read32(io->cookie, (uint64_t)SHENG_LLCC_BASE + SHENG_LLCC_COMMON_OFF, &s->version) ||
        io->llcc_read32(io->cookie, (uint64_t)SHENG_LLCC_BASE + SHENG_LLCC_COMMON_OFF + 0xcu, &status0)) {
        s->observed = UINT32_MAX;
        return;
    }
    s->banks = status0 >> 28;
    if (!sheng_gpu_llcc_version_supported(s->version, s->banks)) {
        s->observed = s->version;
        return;
    }

    bool active = true;
    unsigned empty_banks = 0u;
    uint32_t original[SHENG_LLCC_BITMAP_REG_COUNT];
    uint32_t wanted[SHENG_LLCC_BITMAP_REG_COUNT];
    for (unsigned j = 0u; j < SHENG_LLCC_BITMAP_REG_COUNT; ++j) {
        original[j] = 0u;
        wanted[j] = 0u;
    }

    for (unsigned i = 0u; i < SHENG_LLCC_BANKS; ++i) {
        const uint64_t bank_base = (uint64_t)SHENG_LLCC_BASE + (uint64_t)i * SHENG_LLCC_BANK_STRIDE;
        const uint64_t cfg_base = bank_base + SHENG_LLCC_CFG_OFF;
        const uint64_t act_base = bank_base + (uint64_t)slice_id * SHENG_LLCC_ACT_STRIDE;
        s->bank = i;

        s->offset = slice_id * 8u;
        if (io->llcc_read32(io->cookie, cfg_base + s->offset, &s->observed) ||
            io->llcc_read32(io->cookie, cfg_base + 4u + slice_id * 8u, &s->config) ||
            io->llcc_read32(io->cookie, cfg_base + 0x100u + slice_id * 4u, &s->ways) ||
            io->llcc_read32(io->cookie, act_base + 4u, &s->before)) {
            s->observed = UINT32_MAX;
            return;
        }
        /* Require res_ways == 0 and status in known active (1) or deactivated (2) state. */
        if (s->observed != 0u || ((s->before & 3u) != 1u && (s->before & 3u) != 2u)) {
            if (s->observed == 0u) {
                s->offset = slice_id * SHENG_LLCC_ACT_STRIDE + 4u;
                s->observed = s->before;
            }
            return;
        }

        const bool empty = (s->config == 0u && s->ways == 0u && (s->before & 3u) == 2u);
        if (empty) {
            ++empty_banks;
        } else if (s->config != attr || s->ways != SHENG_LLCC_BONUS_WAYS) {
            s->offset = (s->config != attr) ? (4u + slice_id * 8u) : (0x100u + slice_id * 4u);
            s->observed = (s->config != attr) ? s->config : s->ways;
            return;
        }

        for (unsigned j = 0u; j < SHENG_LLCC_BITMAP_REG_COUNT; ++j) {
            const uint32_t reg = sheng_llcc_bitmap_regs[j];
            s->offset = reg;
            if (io->llcc_read32(io->cookie, cfg_base + reg, &s->observed)) {
                s->observed = UINT32_MAX;
                return;
            }
            /* VICT_PRIO (0xf30) resets to 0xffffffff on v4.1/v5.0 hardware; all other bitmap regs must not read all-1s.
             * Also require all 4 banks to agree before touching any shared per-SCID bitmap bit. */
            if ((s->observed == UINT32_MAX && reg != SHENG_LLCC_REG_VICT_PRIO) ||
                (i > 0u && original[j] != s->observed)) {
                return;
            }
            original[j] = s->observed;
            wanted[j] = sheng_gpu_llcc_bitmap_want(reg, s->observed, slice_id, is_htw);
            if (!empty && s->observed != wanted[j]) {
                return;
            }
        }
        active = active && ((s->before & 3u) == 1u);
    }

    if (empty_banks != 0u) {
        if (empty_banks != SHENG_LLCC_BANKS) {
            s->bank = SHENG_LLCC_FAIL_SRC_BROADCAST;
            s->offset = 4u + slice_id * 8u;
            s->observed = empty_banks;
            return;
        }
        const uint64_t bcast_cfg = (uint64_t)SHENG_LLCC_BROADCAST + SHENG_LLCC_CFG_OFF;
        s->bank = SHENG_LLCC_FAIL_SRC_BROADCAST;
        for (unsigned j = 0u; j < SHENG_LLCC_BITMAP_REG_COUNT; ++j) {
            const uint32_t reg = sheng_llcc_bitmap_regs[j];
            s->offset = reg;
            if (io->llcc_read32(io->cookie, bcast_cfg + reg, &s->observed) || s->observed != original[j])
                return;
        }

        bool wrote_ok = !io->llcc_write32(io->cookie, bcast_cfg + 4u + slice_id * 8u, attr) &&
                        !io->llcc_write32(io->cookie, bcast_cfg + 0x100u + slice_id * 4u, SHENG_LLCC_BONUS_WAYS);
        for (unsigned j = 0u; wrote_ok && j < SHENG_LLCC_BITMAP_REG_COUNT; ++j) {
            if (original[j] != wanted[j])
                wrote_ok = !io->llcc_write32(io->cookie, bcast_cfg + sheng_llcc_bitmap_regs[j], wanted[j]);
        }
        io->barrier(io->cookie);

        bool verified = wrote_ok;
        for (unsigned i = 0u; verified && i < SHENG_LLCC_BANKS; ++i) {
            const uint64_t cfg_base = (uint64_t)SHENG_LLCC_BASE + (uint64_t)i * SHENG_LLCC_BANK_STRIDE + SHENG_LLCC_CFG_OFF;
            s->bank = i;
            if (io->llcc_read32(io->cookie, cfg_base + 4u + slice_id * 8u, &s->config) ||
                io->llcc_read32(io->cookie, cfg_base + 0x100u + slice_id * 4u, &s->ways)) {
                verified = false;
                s->offset = 4u + slice_id * 8u;
                s->observed = UINT32_MAX;
                break;
            }
            if (s->config != attr || s->ways != SHENG_LLCC_BONUS_WAYS) {
                verified = false;
                s->offset = (s->config != attr) ? (4u + slice_id * 8u) : (0x100u + slice_id * 4u);
                s->observed = (s->config != attr) ? s->config : s->ways;
                break;
            }
            for (unsigned j = 0u; j < SHENG_LLCC_BITMAP_REG_COUNT; ++j) {
                const uint32_t reg = sheng_llcc_bitmap_regs[j];
                s->offset = reg;
                if (io->llcc_read32(io->cookie, cfg_base + reg, &s->observed) || s->observed != wanted[j]) {
                    verified = false;
                    break;
                }
            }
        }

        if (!verified) {
            for (unsigned j = 0u; j < SHENG_LLCC_BITMAP_REG_COUNT; ++j) {
                if (original[j] != wanted[j])
                    (void)io->llcc_write32(io->cookie, bcast_cfg + sheng_llcc_bitmap_regs[j], original[j]);
            }
            (void)io->llcc_write32(io->cookie, bcast_cfg + 0x100u + slice_id * 4u, 0u);
            (void)io->llcc_write32(io->cookie, bcast_cfg + 4u + slice_id * 8u, 0u);
            io->barrier(io->cookie);
            return;
        }
    }

    s->stage = 2u;
    if (!active) {
        const uint64_t bcast_act = (uint64_t)SHENG_LLCC_BROADCAST + (uint64_t)slice_id * SHENG_LLCC_ACT_STRIDE;
        s->bank = SHENG_LLCC_FAIL_SRC_BROADCAST;
        s->offset = slice_id * SHENG_LLCC_ACT_STRIDE;
        if (io->llcc_write32(io->cookie, bcast_act + 0u, 3u)) return;
        io->barrier(io->cookie);
        if (io->llcc_write32(io->cookie, bcast_act + 0u, 2u)) return;
        io->barrier(io->cookie);

        for (unsigned us = 0u; us < SHENG_LLCC_ACT_POLL_US; ++us) {
            bool all_active = true;
            for (unsigned i = 0u; i < SHENG_LLCC_BANKS; ++i) {
                const uint64_t act_base = (uint64_t)SHENG_LLCC_BASE + (uint64_t)i * SHENG_LLCC_BANK_STRIDE +
                                          (uint64_t)slice_id * SHENG_LLCC_ACT_STRIDE;
                uint32_t st = 0u;
                if (io->llcc_read32(io->cookie, act_base + 4u, &st)) {
                    s->bank = i;
                    s->offset = slice_id * SHENG_LLCC_ACT_STRIDE + 4u;
                    s->observed = UINT32_MAX;
                    return;
                }
                s->after = st;
                if ((st & 0x13u) != 0x11u) {
                    all_active = false;
                    s->bank = i;
                    s->offset = slice_id * SHENG_LLCC_ACT_STRIDE + 4u;
                    s->observed = st;
                }
            }
            if (all_active) {
                active = true;
                break;
            }
            io->delay_us(io->cookie, 1u);
        }
        if (!active) return;
        (void)io->llcc_write32(io->cookie, bcast_act + 8u, 1u);
        io->barrier(io->cookie);
    } else {
        s->after = s->before;
    }

    s->bank = 0u;
    s->offset = 0u;
    s->observed = 0u;
    s->stage = 3u;
}

static inline bool sheng_gpu_llcc_program_gbif(
    const ShengGpuLlccIo *io,
    ShengGpuLlccSliceState *gpu_state)
{
    if (!io || !gpu_state || !io->gpu_read32 || !io->gpu_write32 || !io->barrier)
        return false;
    const uint32_t route0 = sheng_gpu_llcc_gbif_route0(SHENG_LLCC_SLICE_GPU);
    const uint32_t route1 = sheng_gpu_llcc_gbif_route1(SHENG_LLCC_SLICE_GPU);
    uint32_t prev0 = 0u, prev1 = 0u;
    gpu_state->bank = SHENG_LLCC_FAIL_SRC_GBIF;
    gpu_state->offset = SHENG_A740_GBIF_SCACHE_CNTL0;
    if (io->gpu_read32(io->cookie, SHENG_A740_GBIF_SCACHE_CNTL0, &prev0) ||
        io->gpu_read32(io->cookie, SHENG_A740_GBIF_SCACHE_CNTL1, &prev1) ||
        prev0 == UINT32_MAX || prev1 == UINT32_MAX) {
        gpu_state->observed = (prev0 == UINT32_MAX) ? prev0 : prev1;
        return false;
    }

    bool ok = !io->gpu_write32(io->cookie, SHENG_A740_GBIF_SCACHE_CNTL1, route1) &&
              !io->gpu_write32(io->cookie, SHENG_A740_GBIF_SCACHE_CNTL0, route0);
    io->barrier(io->cookie);
    if (ok) {
        ok = !io->gpu_read32(io->cookie, SHENG_A740_GBIF_SCACHE_CNTL0, &gpu_state->route[0]) &&
             !io->gpu_read32(io->cookie, SHENG_A740_GBIF_SCACHE_CNTL1, &gpu_state->route[1]) &&
             gpu_state->route[0] == route0 && gpu_state->route[1] == route1;
    }
    if (!ok) {
        gpu_state->offset = (gpu_state->route[0] != route0) ? SHENG_A740_GBIF_SCACHE_CNTL0 : SHENG_A740_GBIF_SCACHE_CNTL1;
        gpu_state->observed = (gpu_state->route[0] != route0) ? gpu_state->route[0] : gpu_state->route[1];
        (void)io->gpu_write32(io->cookie, SHENG_A740_GBIF_SCACHE_CNTL0, prev0);
        (void)io->gpu_write32(io->cookie, SHENG_A740_GBIF_SCACHE_CNTL1, prev1);
        io->barrier(io->cookie);
        return false;
    }
    gpu_state->bank = 0u;
    gpu_state->offset = 0u;
    gpu_state->observed = 0u;
    gpu_state->stage = 4u;
    return true;
}

static inline void sheng_gpu_llcc_publish_telemetry(
    volatile uint32_t *tel,
    bool enabled,
    const ShengGpuLlccSliceState *gpu_s,
    const ShengGpuLlccSliceState *htw_s,
    uint32_t reprograms)
{
    if (!tel) return;
    tel[SHENG_LLCC_TEL_ENABLED]    = enabled ? 1u : 0u;
    tel[SHENG_LLCC_TEL_GPU_STAGE]  = gpu_s ? (uint32_t)gpu_s->stage : 0u;
    tel[SHENG_LLCC_TEL_HTW_STAGE]  = htw_s ? (uint32_t)htw_s->stage : 0u;
    tel[SHENG_LLCC_TEL_REPROGRAMS] = reprograms;
    tel[SHENG_LLCC_TEL_VERSION]    = gpu_s ? gpu_s->version : 0u;
    tel[SHENG_LLCC_TEL_BANKS]      = gpu_s ? gpu_s->banks : 0u;
    tel[SHENG_LLCC_TEL_GPU_BEFORE] = gpu_s ? gpu_s->before : 0u;
    tel[SHENG_LLCC_TEL_GPU_AFTER]  = gpu_s ? gpu_s->after : 0u;
    tel[SHENG_LLCC_TEL_HTW_BEFORE] = htw_s ? htw_s->before : 0u;
    tel[SHENG_LLCC_TEL_HTW_AFTER]  = htw_s ? htw_s->after : 0u;
    tel[SHENG_LLCC_TEL_ROUTE0]     = gpu_s ? gpu_s->route[0] : 0u;
    tel[SHENG_LLCC_TEL_ROUTE1]     = gpu_s ? gpu_s->route[1] : 0u;
    if (gpu_s && gpu_s->stage < 4u) {
        tel[SHENG_LLCC_TEL_FAIL_BANK] = gpu_s->bank;
        tel[SHENG_LLCC_TEL_FAIL_OFF]  = gpu_s->offset;
        tel[SHENG_LLCC_TEL_FAIL_OBS]  = gpu_s->observed;
    } else if (htw_s && htw_s->stage < 3u) {
        tel[SHENG_LLCC_TEL_FAIL_BANK] = htw_s->bank;
        tel[SHENG_LLCC_TEL_FAIL_OFF]  = htw_s->offset;
        tel[SHENG_LLCC_TEL_FAIL_OBS]  = htw_s->observed;
    } else {
        tel[SHENG_LLCC_TEL_FAIL_BANK] = 0u;
        tel[SHENG_LLCC_TEL_FAIL_OFF]  = 0u;
        tel[SHENG_LLCC_TEL_FAIL_OBS]  = 0u;
    }
    tel[SHENG_LLCC_TEL_RESERVED] = 0u;
}

static inline void sheng_gpu_llcc_configure(
    const ShengGpuLlccIo *io,
    bool enabled,
    ShengGpuLlccSliceState *gpu_s,
    ShengGpuLlccSliceState *htw_s,
    uint32_t *reprograms,
    volatile uint32_t *tel)
{
    if (!gpu_s || !htw_s) return;
    if (!enabled) {
        const ShengGpuLlccSliceState zero = {0u, 0u, 0u, 0u, 0u, 0u, 0u, {0u, 0u}, 0u, 0u, 0u};
        *gpu_s = zero;
        *htw_s = zero;
        if (reprograms) *reprograms = 0u;
        sheng_gpu_llcc_publish_telemetry(tel, false, gpu_s, htw_s, 0u);
        return;
    }
    const ShengGpuLlccSliceState zero = {0u, 0u, 0u, 0u, 0u, 0u, 0u, {0u, 0u}, 0u, 0u, 0u};
    *gpu_s = zero;
    *htw_s = zero;
    sheng_gpu_llcc_activate_slice(io, gpu_s, SHENG_LLCC_SLICE_GPU, false);
    if (gpu_s->stage == 3u && sheng_gpu_llcc_program_gbif(io, gpu_s)) {
        if (reprograms) ++(*reprograms);
        sheng_gpu_llcc_activate_slice(io, htw_s, SHENG_LLCC_SLICE_GPUHTW, true);
    }
    sheng_gpu_llcc_publish_telemetry(tel, true, gpu_s, htw_s, reprograms ? *reprograms : 0u);
}

/* Fast restart helper after GPU RBBM_SW_RESET_CMD: LLCC slices remain active in SoC SRAM,
 * while GPU-side GBIF_SCACHE_CNTL0/1 must be re-programmed once GX/GBIF comes out of reset. */
static inline bool sheng_gpu_llcc_reprogram_on_restart(
    const ShengGpuLlccIo *io,
    bool enabled,
    ShengGpuLlccSliceState *gpu_s,
    const ShengGpuLlccSliceState *htw_s,
    uint32_t *reprograms,
    volatile uint32_t *tel)
{
    if (!enabled || !gpu_s || gpu_s->stage != 4u) return false;
    const bool ok = sheng_gpu_llcc_program_gbif(io, gpu_s);
    if (ok && reprograms) ++(*reprograms);
    else if (!ok) gpu_s->stage = 3u;
    sheng_gpu_llcc_publish_telemetry(tel, true, gpu_s, htw_s, reprograms ? *reprograms : 0u);
    return ok;
}

#endif /* SHENG_GPU_LLCC_H */
