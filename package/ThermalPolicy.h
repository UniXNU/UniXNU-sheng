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
            /* R10: A510 (d0) sits on separate VDD_APC0 rail: decouple from VDD_APC1 p_lmh_active and mild
             * p_hot_mc (85-94 C) so spilled GC/C2/Sound/chunk workers run at 1785-2016 MHz instead of 1344-1459 MHz.
             * Shed progressively at high d0/package soak; PR #171 TRAPPING/SLEEPING (-> gEFloorKHz >= 768 MHz)
             * and DDR mem_thermal_active (<= 66%) remain unchanged. */
            (void)p_lmh_active;
            if ((domain_mc != THERMAL_NONE && domain_mc >= 98000) ||
                (p_hot_mc != THERMAL_NONE && p_hot_mc >= 102000)) {
                pct = 73u; /* >= 1459.2 MHz on 2016 MHz LUT */
            } else if ((domain_mc != THERMAL_NONE && domain_mc >= 94000) ||
                       (p_hot_mc != THERMAL_NONE && p_hot_mc >= 98000)) {
                pct = 83u; /* >= 1670.4 MHz on 2016 MHz LUT */
            } else if ((domain_mc != THERMAL_NONE && domain_mc >= 90000) ||
                       (p_hot_mc != THERMAL_NONE && p_hot_mc >= 95000)) {
                pct = 89u; /* >= 1785.6 MHz on 2016 MHz LUT */
            }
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

/* R6: LMh/load-reactive Gold (d1) anti-overvoltage cap protecting Prime X3 (d2) on shared VDD_APC1.
 * During active framing when Prime X3 (d2) is loaded (>= 750 pm), 4 busy Gold cores voting 2.80 GHz
 * blow VDD_APC1's HW LMh power/current budget and clip BOTH d1 (down to 1920-2188 MHz) and d2 (down
 * to 2227-2592 MHz). Capping d1 to a healthy 2188.8-2457.6 MHz ceiling (strict floor >= 2188.8 MHz)
 * avoids the 2.80 GHz over-voltage cliff without ever starving Server/C2/WindowServer. */
/* R11: Efficiency-knee cap for A510 (d0) during active framing/gold_shed so 3xA510 never hits the
 * 1785-2016 MHz V^2*f cliff that steals 365-614 MHz from Prime X3 (d2) via SM8550 package power LMh.
 * Normal framing caps d0 <= 1344 MHz; active d2 clipping sheds d0 immediately to 1017.6 MHz (or 902.4 MHz
 * on severe d2 clip < 92%), always preserving the spinlock-safe gEFloorKHz (>= 768 MHz). */
static inline uint32_t sheng_d0_framing_cap_khz(
    uint32_t non_turbo_max_khz,
    uint32_t e_floor_khz,
    int enabled,
    int framing,
    uint32_t d2_busy_pm,
    int d2_clipped,
    int d2_severe_clip,
    int p_lmh_active,
    unsigned gold_shed_level)
{
    if (!enabled || (!framing && !gold_shed_level) || d2_busy_pm < 500u || non_turbo_max_khz < 1500000u)
        return non_turbo_max_khz;
    uint32_t cap = 1344000u;
    if (d2_severe_clip) cap = 902400u;
    else if (d2_clipped || p_lmh_active) cap = 1017600u;
    if (e_floor_khz && cap < e_floor_khz) cap = e_floor_khz;
    if (cap > non_turbo_max_khz) cap = non_turbo_max_khz;
    return cap;
}

static inline uint32_t sheng_d1_lmh_cap_khz(
    uint32_t non_turbo_max_khz,
    uint32_t cap_khz,
    int enabled,
    int framing,
    uint32_t d2_busy_pm,
    int d2_clipped,
    unsigned d1_hot_cores,
    int32_t p_hot_mc,
    unsigned gold_shed_level)
{
    if (!enabled || (!framing && !gold_shed_level) || d2_busy_pm < 500u || non_turbo_max_khz < 2000000u)
        return non_turbo_max_khz;
    uint32_t base = cap_khz ? cap_khz : 2323200u;
    if (base < 2188800u) base = 2188800u;
    if (base > non_turbo_max_khz) base = non_turbo_max_khz;
    const uint32_t tighter = base > 2188800u ? 2188800u : base;

    /* R11: When gold_shed (0xBFu or 0x9Fu) still sees active d2 LMh clipping, trim d1 1 OPP to 2054.4 MHz
     * to free VDD_APC1 headroom while preserving 3-Gold parallelism (0xBFu) before escalating to 0x9Fu. */
    if (gold_shed_level >= 1u && d2_clipped) {
        const uint32_t shed_clip_cap = 2054400u;
        return shed_clip_cap < non_turbo_max_khz ? shed_clip_cap : non_turbo_max_khz;
    }
    if (d2_clipped || d1_hot_cores >= 3u) {
        return tighter < non_turbo_max_khz ? tighter : non_turbo_max_khz;
    }
    if (d1_hot_cores >= 2u || gold_shed_level != 0u) {
        if (p_hot_mc != THERMAL_NONE && p_hot_mc >= 85000) {
            return tighter < non_turbo_max_khz ? tighter : non_turbo_max_khz;
        }
        return base;
    }
    if (p_hot_mc != THERMAL_NONE && p_hot_mc >= 90000) {
        const uint32_t warm_cap = 2457600u;
        return warm_cap < non_turbo_max_khz ? warm_cap : non_turbo_max_khz;
    }
    return non_turbo_max_khz;
}

/* R12: 0xBFu-fixed-default Gold WFI core-parking policy for SM8550 VDD_APC1.
 * - Mode 1 (default, fixed Stage-1): parks cpu6 (0xBFu, 3 Gold + 1 Prime) for unstarved static & dynamic
 *   parallelism without ever latching into 0x9Fu (2 Gold) on transient dynamic chunk-streaming bursts.
 * - Mode 2: forced Stage-2 (0x9Fu, parks cpu5-6, manual override).
 * - Mode 3: adaptive Stage-1 0xBFu <-> last-resort Stage-2 0x9Fu (>= 800 ms deep d2 HW LMh clipping
 *   < 87% nonTurboMax / <= 2476.8 MHz after arming, 1:1 leaky-bucket decay, 1.5 s unclipped relaxation).
 * - Mode 0: disabled (0xFFu). */
#define SHENG_CPU_MASK_ALL         0xFFu
#define SHENG_CPU_MASK_SHED_A710_1 0xBFu
#define SHENG_CPU_MASK_SHED_A710_2 0x9Fu

struct sheng_gold_shed_state {
    uint8_t active;
    uint8_t stage2_clip_armed;
    uint64_t hold_ns;
    uint64_t stage2_clip_ns;
    uint64_t stage2_hold_ns;
};

static inline uint32_t sheng_gold_shed_update(
    struct sheng_gold_shed_state *st,
    unsigned shed_mode,
    int ready,
    int framing,
    uint32_t d2_busy_pm,
    int d2_clipped,
    int d2_stage2_clip,
    unsigned d1_hot_cores,
    uint32_t pressure_level,
    uint64_t dt_ns)
{
    if (!st) return SHENG_CPU_MASK_ALL;
    if (shed_mode == 0u || !ready || pressure_level >= 3u) {
        st->active = 0u;
        st->stage2_clip_armed = 0u;
        st->hold_ns = 0ull;
        st->stage2_clip_ns = 0ull;
        st->stage2_hold_ns = 0ull;
        return SHENG_CPU_MASK_ALL;
    }
    const uint8_t init_level = (shed_mode == 2u) ? 2u : 1u;
    if (!st->active) {
        if (framing && d2_busy_pm >= 500u && (d2_clipped || d1_hot_cores >= 3u)) {
            st->active = init_level;
            st->stage2_clip_armed = 0u;
            st->hold_ns = 1000000000ull;
            st->stage2_clip_ns = 0ull;
            st->stage2_hold_ns = (init_level == 2u) ? 1500000000ull : 0ull;
            return (st->active >= 2u) ? SHENG_CPU_MASK_SHED_A710_2 : SHENG_CPU_MASK_SHED_A710_1;
        }
        return SHENG_CPU_MASK_ALL;
    }
    /* Active framing keeps Prime X3 loaded: hold Stage-1 or manage last-resort Stage-2 transitions. */
    if (framing && d2_busy_pm >= 400u) {
        st->hold_ns = 1000000000ull;
        if (shed_mode == 2u) {
            st->active = 2u;
            st->stage2_clip_armed = 0u;
            st->stage2_clip_ns = 0ull;
            st->stage2_hold_ns = 1500000000ull;
            return SHENG_CPU_MASK_SHED_A710_2;
        }
        if (shed_mode == 1u) {
            st->active = 1u;
            st->stage2_clip_armed = 0u;
            st->stage2_clip_ns = 0ull;
            st->stage2_hold_ns = 0ull;
            return SHENG_CPU_MASK_SHED_A710_1;
        }
        /* Mode 3 (adaptive 1 -> 2 -> 1): arm on first deep-clip sample so a single late wake cannot
         * instantaneously escalate, then accumulate with 1:1 leaky-bucket decay up to 800 ms (overflow-safe). */
        if (st->active == 1u) {
            if (d2_stage2_clip) {
                if (!st->stage2_clip_armed) {
                    st->stage2_clip_armed = 1u;
                } else if (dt_ns >= 800000000ull - st->stage2_clip_ns) {
                    st->active = 2u;
                    st->stage2_clip_armed = 0u;
                    st->stage2_clip_ns = 0ull;
                    st->stage2_hold_ns = 1500000000ull;
                    return SHENG_CPU_MASK_SHED_A710_2;
                } else {
                    st->stage2_clip_ns += dt_ns;
                }
            } else {
                st->stage2_clip_armed = 0u;
                st->stage2_clip_ns = st->stage2_clip_ns > dt_ns ? st->stage2_clip_ns - dt_ns : 0ull;
            }
            return SHENG_CPU_MASK_SHED_A710_1;
        }
        /* Stage-2 (0x9Fu) last-resort: refresh 1.5 s hold ONLY on actual d2 clipping; once unclipped
         * for 1.5 s, always relax cleanly back to Stage-1 0xBFu (3 Gold cores). */
        if (d2_stage2_clip || d2_clipped) {
            st->stage2_hold_ns = 1500000000ull;
            return SHENG_CPU_MASK_SHED_A710_2;
        }
        if (st->stage2_hold_ns > dt_ns) {
            st->stage2_hold_ns -= dt_ns;
            return SHENG_CPU_MASK_SHED_A710_2;
        }
        st->active = 1u;
        st->stage2_clip_armed = 0u;
        st->stage2_clip_ns = 0ull;
        st->stage2_hold_ns = 0ull;
        return SHENG_CPU_MASK_SHED_A710_1;
    }
    /* Framing or X3 load dropped: decay 1.0 s exit grace before restoring 0xFFu.
     * In adaptive mode 3, keep decaying Stage-2 hold during exit grace so alternating
     * d2_busy < 400 / >= 400 unclipped intervals cannot freeze 0x9Fu -> 0xBFu relaxation. */
    st->stage2_clip_armed = 0u;
    st->stage2_clip_ns = 0ull;
    if (shed_mode >= 3u && st->active >= 2u) {
        if (st->stage2_hold_ns > dt_ns) {
            st->stage2_hold_ns -= dt_ns;
        } else {
            st->active = 1u;
            st->stage2_hold_ns = 0ull;
        }
    }
    if (st->hold_ns > dt_ns) {
        st->hold_ns -= dt_ns;
        return (st->active >= 2u) ? SHENG_CPU_MASK_SHED_A710_2 : SHENG_CPU_MASK_SHED_A710_1;
    }
    st->active = 0u;
    st->hold_ns = 0ull;
    st->stage2_hold_ns = 0ull;
    return SHENG_CPU_MASK_ALL;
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
    if (sum_ns && (sum_busy * 100ull > sum_ns * 85ull || run_ns >= 32000000ull || display_bound)) {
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
