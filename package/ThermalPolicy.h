/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure-C ACK/SM8550-aligned thermal and DCVS policy helpers shared by CpuFreqProbe.cpp and GpuPowerProbe.cpp
 * and exercised directly by host ASan/UBSan tests. Nothing here touches hardware registers. */
#ifndef SHENG_THERMAL_POLICY_H
#define SHENG_THERMAL_POLICY_H
#include <stdint.h>
#include "ThermalProbe.h"

#ifndef SHENG_THERMAL_RO_CONST
#ifdef __APPLE__
#define SHENG_THERMAL_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_THERMAL_RO_CONST
#endif
#endif

/* Check thermal snapshot freshness, tolerating <= 100 ms forward clock skew if samplerThread published
 * concurrently after a reader sampled its own timestamp. */
static inline int sheng_thermal_snapshot_fresh(
    uint32_t sample_count,
    uint64_t sample_ns,
    uint64_t now_ns,
    uint64_t max_age_ns)
{
    if (!sample_count || !sample_ns) return 0;
    if (now_ns >= sample_ns) return (now_ns - sample_ns) <= max_age_ns;
    return (sample_ns - now_ns) <= 100000000ull;
}

/* Update DDR/mem-thermal hysteresis state (ACK kalama-thermal.dtsi ddr0-config: trip 90 C, clear < 85 C). */
static inline void sheng_thermal_mem_update(int *active, int32_t mem_mc)
{
    if (!active) return;
    if (mem_mc == THERMAL_NONE) {
        *active = 0;
    } else if (mem_mc >= 90000) {
        *active = 1;
    } else if (mem_mc < 85000) {
        *active = 0;
    }
}

/* Domain-aware active thermal cap (% of non-turbo max):
 * - PR #171 board safety overrides always win: SLEEPING (4) -> E floor / P 50%; TRAPPING (3) -> E floor / P 65%.
 * - E-cluster (d0, 3xA510) sheds power FIRST when P clusters are warm (>= 85 C) or under HW LMh, freeing SoC power
 *   budget for Gold (d1) and Prime X3 (d2) instead of letting A510 stay pinned at 2.016 GHz while P throttles.
 * - Gold (d1) stays 100% below 98 C and ramps smoothly 100% -> 65% across 98..106 C (HW LMh regulates sub-ms).
 * - Prime (d2) stays 100% below 100 C and ramps smoothly 100% -> 65% across 100..107 C.
 * - DDR mem-thermal active (>= 90 C, clears < 85 C) bounds d1/d2 to <= 85% and d0 to <= 66%. */
static inline uint32_t sheng_thermal_domain_cap_pct(
    unsigned domain,
    int32_t domain_mc,
    int32_t p_hot_mc,
    uint32_t pressure_level,
    int p_lmh_active,
    int e_shed_enabled,
    int mem_thermal_active)
{
    if (pressure_level >= 4u) return domain == 0u ? 0u : 50u;
    if (pressure_level == 3u) return domain == 0u ? 0u : 65u;

    uint32_t pct = 100u;
    if (domain == 0u) {
        if (e_shed_enabled) {
            int32_t hot_mc = domain_mc;
            if (p_hot_mc != THERMAL_NONE && (hot_mc == THERMAL_NONE || p_hot_mc > hot_mc)) hot_mc = p_hot_mc;
            if (hot_mc != THERMAL_NONE && hot_mc >= 95000) pct = 45u;
            else if (hot_mc != THERMAL_NONE && hot_mc >= 90000) pct = 50u;
            else if ((hot_mc != THERMAL_NONE && hot_mc >= 85000) || p_lmh_active) pct = 55u;
            else if (hot_mc != THERMAL_NONE && hot_mc >= 80000) pct = 65u;
        } else if (domain_mc != THERMAL_NONE && domain_mc >= 98000) {
            if (domain_mc >= 106000) pct = 65u;
            else pct = 100u - (uint32_t)(((uint64_t)(domain_mc - 98000) * 35ull) / 8000ull);
        }
        if (mem_thermal_active && pct > 66u) pct = 66u;
        return pct;
    }

    if (domain == 1u) {
        if (domain_mc != THERMAL_NONE && domain_mc >= 98000) {
            if (domain_mc >= 106000) pct = 65u;
            else pct = 100u - (uint32_t)(((uint64_t)(domain_mc - 98000) * 35ull) / 8000ull);
        }
    } else {
        if (domain_mc != THERMAL_NONE && domain_mc >= 100000) {
            if (domain_mc >= 107000) pct = 65u;
            else pct = 100u - (uint32_t)(((uint64_t)(domain_mc - 100000) * 35ull) / 7000ull);
        }
    }

    if (mem_thermal_active && pct > 85u) pct = 85u;
    return pct;
}

/* Convert domain thermal cap percentage to kHz, always preserving the spinlock-safe E-cluster floor. */
static inline uint32_t sheng_thermal_domain_cap_khz(
    unsigned domain,
    uint32_t non_turbo_max_khz,
    uint32_t e_floor_khz,
    int32_t domain_mc,
    int32_t p_hot_mc,
    uint32_t pressure_level,
    int p_lmh_active,
    int e_shed_enabled,
    int mem_thermal_active)
{
    const uint32_t pct = sheng_thermal_domain_cap_pct(
        domain, domain_mc, p_hot_mc, pressure_level, p_lmh_active, e_shed_enabled, mem_thermal_active);
    uint64_t cap = ((uint64_t)non_turbo_max_khz * (uint64_t)pct) / 100ull;
    if (domain == 0u && e_floor_khz && non_turbo_max_khz >= 1500000u && cap < e_floor_khz) {
        cap = e_floor_khz;
    }
    if (cap > non_turbo_max_khz) cap = non_turbo_max_khz;
    return (uint32_t)cap;
}

/* Prime-protecting cooperative shedding for active frame workloads:
 * When framing with Prime X3 (d2) heavily loaded (busy >= 700/1000) and package thermal/HW-LMh
 * pressure rises, step 4x Gold (d1) off its 2.80 GHz peak voltage corner BEFORE shared-package HW
 * LMh pulls Prime down from 2956.8 MHz:
 * - Step 1 (d1_lmh_held or p_hot_mc >= 85 C): cap d1 to 83% (~2323 MHz, floor >= 1804.8 MHz).
 * - Step 2 (d2_lmh_held): cap d1 to 75% (~2092 MHz, floor >= 1804.8 MHz) and shed d0 down to
 *   e_floor_khz (>= 768 MHz spinlock-safe floor).
 * Prime (d2) is never capped here; PR #171 board safety & ACK per-domain curves always win via min(). */
static inline uint32_t sheng_thermal_prime_shed_cap_khz(
    unsigned domain,
    uint32_t non_turbo_max_khz,
    uint32_t e_floor_khz,
    int32_t p_hot_mc,
    int framing,
    uint64_t d2_busy_pm,
    int d1_lmh_held,
    int d2_lmh_held,
    int d1_shed_enabled)
{
    if (!d1_shed_enabled || !framing || d2_busy_pm < 700ull) {
        return non_turbo_max_khz;
    }
    if (domain == 0u) {
        if (d2_lmh_held && e_floor_khz && non_turbo_max_khz >= 1500000u) {
            return e_floor_khz < non_turbo_max_khz ? e_floor_khz : non_turbo_max_khz;
        }
        return non_turbo_max_khz;
    }
    if (domain == 1u) {
        uint32_t pct = 100u;
        if (d2_lmh_held) {
            pct = 75u;
        } else if (d1_lmh_held || (p_hot_mc != THERMAL_NONE && p_hot_mc >= 85000)) {
            pct = 83u;
        } else {
            return non_turbo_max_khz;
        }
        uint64_t cap = ((uint64_t)non_turbo_max_khz * (uint64_t)pct) / 100ull;
        const uint32_t d1_floor_khz = 1804800u;
        if (non_turbo_max_khz >= d1_floor_khz && cap < d1_floor_khz) {
            cap = d1_floor_khz;
        }
        if (cap > non_turbo_max_khz) cap = non_turbo_max_khz;
        return (uint32_t)cap;
    }
    return non_turbo_max_khz;
}

/* GPU DCVS thermal ceiling state with 2 C hysteresis (SM8550 Adreno 740 OPP 1..8: 220..680 MHz). */
struct sheng_gpu_thermal_state {
    uint8_t tier;
};

static inline unsigned sheng_gpu_thermal_cap_level(
    struct sheng_gpu_thermal_state *st,
    int32_t gpu_mc,
    uint32_t pressure_level,
    unsigned top_level,
    int thermal_enabled)
{
    unsigned cap = top_level < 1u ? 1u : top_level;
    if (thermal_enabled && st) {
        static const int32_t kTrips[3] SHENG_THERMAL_RO_CONST = {88000, 92000, 96000};
        static const uint8_t kTierCap[4] SHENG_THERMAL_RO_CONST = {8u, 7u, 6u, 4u};
        static const int32_t kHyst = 2000;
        unsigned tier = 0u;
        if (gpu_mc != THERMAL_NONE) {
            for (unsigned t = 0u; t < 3u; ++t) {
                const int32_t thr = st->tier > t ? kTrips[t] - kHyst : kTrips[t];
                if (gpu_mc < thr) break;
                tier = t + 1u;
            }
        }
        st->tier = (uint8_t)tier;
        if (kTierCap[tier] < cap) cap = kTierCap[tier];
        if (pressure_level == 3u && cap > 4u) cap = 4u;
    }
    /* Always enforce SLEEPING (4) safety clamp even when the progressive GPU thermal curve is disabled. */
    if (pressure_level >= 4u && cap > 1u) cap = 1u;
    return cap < 1u ? 1u : cap;
}

/* Decide GPU OPP level for one DCVS window; thermal_cap always overrides floor, touch boost, and wake boost. */
struct sheng_gpu_dcvs_decision {
    unsigned want;
    unsigned reason;
    unsigned down;
    int rested;
};

static inline unsigned sheng_gpu_level_for_mhz(const uint32_t *mhz_table, unsigned top_level, uint64_t mhz)
{
    unsigned l = 1u;
    while (l < top_level && mhz_table[l] < mhz) ++l;
    return l;
}

static inline struct sheng_gpu_dcvs_decision sheng_gpu_dcvs_decide(
    const uint32_t *mhz_table,
    unsigned top_level,
    unsigned cur,
    unsigned floor,
    unsigned active_floor,
    unsigned thermal_cap,
    unsigned down,
    unsigned hold,
    uint64_t sum_busy,
    uint64_t sum_ns,
    uint64_t run_ns,
    uint64_t need,
    uint64_t peak,
    uint64_t quiet_ns,
    int light_active,
    int span_active,
    int display_bound,
    int touch_boost,
    int wake_boost)
{
    struct sheng_gpu_dcvs_decision out = {cur, 0u, down, 0};
    if (sum_ns && (sum_busy * 100ull > sum_ns * 75ull || run_ns >= 32000000ull || display_bound)) {
        out.want = top_level;
        out.reason = 1u;
    } else {
        const unsigned need_lvl = sheng_gpu_level_for_mhz(mhz_table, top_level, (need * 115ull) / 100ull);
        if (need_lvl > cur) {
            out.want = need_lvl;
            out.reason = 2u;
        } else if (light_active || span_active) {
            const unsigned min_active = light_active ? active_floor : floor;
            if (cur < min_active) {
                out.want = min_active;
                out.reason = 2u;
            } else if (cur > min_active && peak * 100ull <= (uint64_t)mhz_table[cur - 1u] * 85ull) {
                out.down = down + 1u;
                if (out.down >= 4u + hold) {
                    out.want = cur - 1u;
                    out.reason = 3u;
                }
            } else {
                out.down = 0u;
            }
        } else {
            if (quiet_ns >= 400000000ull) {
                out.want = floor;
                out.reason = 4u;
                out.rested = 1;
            }
        }
    }
    if (touch_boost) {
        out.want = top_level;
        out.reason = 5u;
    } else if (wake_boost) {
        const uint64_t wake_mhz = (uint64_t)mhz_table[cur] * 2ull > 578ull ? (uint64_t)mhz_table[cur] * 2ull : 578ull;
        const unsigned wake = sheng_gpu_level_for_mhz(mhz_table, top_level, wake_mhz);
        if (out.want < wake) {
            out.want = wake;
            out.reason = 6u;
        }
    }
    if (out.want < floor) {
        out.want = floor;
        out.reason = 7u;
    }
    if (thermal_cap >= 1u && out.want > thermal_cap) {
        out.want = thermal_cap;
        out.reason = 3u;
    }
    return out;
}

#endif
