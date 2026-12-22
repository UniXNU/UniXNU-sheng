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

/* Sustained 3D / GPU-render workload detector for MC120 power redistribution
 * (d0 efficiency-knee cap, d1 LMh cap, and Gold A710 WFI core-parking).
 *
 * Plain `framing` fires on any two GPU submits within 64 ms, including ordinary
 * WindowServer desktop compositing and brief desktop UI/video submits (ControlCenter,
 * Music, Safari, Chrome) where GPU busy stays low (0-16%) and Prime X3 is not
 * dominated by a GPU render thread. Parking cpu6 (0xBFu) or capping A510 to
 * 1344/1017/902 MHz during all-core desktop app restore slows aggregate throughput.
 *
 * A sustained render workload requires an active non-WindowServer GPU render lease
 * (`has_gpu_render`) plus either:
 *   - sustained GPU load (`gpu_busy_pm >= 250` to enter, `>= 200` to hold; already
 *     smoothed across the 3-window ~48 ms GPU DCVS span), OR
 *   - sustained Prime X3 occupancy by a `role >= 3` render thread (leaky bucket:
 *     +2 on hit, -1 on miss, enter at >= 10 [~40 ms at 8 ms poll], exit <= 3, max 16;
 *     rejects < 33% duty-cycle UI submits while locking onto CPU-bound 3D renderers). */
struct sheng_render_workload_state {
    uint8_t duty;
    uint8_t active;
};

static inline int sheng_render_workload_update(
    struct sheng_render_workload_state *st,
    int framing,
    int has_gpu_render,
    int prime_is_render,
    uint32_t gpu_busy_pm)
{
    if (!st) return framing ? 1 : 0;
    if (!framing || !has_gpu_render) {
        st->duty = st->duty > 2u ? (uint8_t)(st->duty - 2u) : 0u;
        if (st->duty <= 3u) st->active = 0u;
        return st->active ? 1 : 0;
    }
    const uint32_t gpu_thr = st->active ? 200u : 250u;
    if (gpu_busy_pm >= gpu_thr) {
        st->duty = 16u;
        st->active = 1u;
        return 1;
    }
    if (prime_is_render) {
        st->duty = (uint8_t)(st->duty + 2u > 16u ? 16u : st->duty + 2u);
    } else if (st->duty > 0u) {
        --st->duty;
    }
    if (!st->active && st->duty >= 10u) {
        st->active = 1u;
    } else if (st->active && st->duty <= 3u) {
        st->active = 0u;
    }
    return st->active ? 1 : 0;
}

/* Sustained GPU-bound gaming detector for CPU/L3 efficiency-knee thermal-budget sharing.
 *
 * Engages ONLY when a sustained non-WindowServer GPU renderer is truly GPU-bound (render_framing != 0,
 * gpu_busy_pm >= 800 to enter, >= 720 to hold across ~40 ms leaky-bucket window) AND P-cores are NOT
 * saturated (entry requires d1 < 750 && d2 < 780; active knee releases immediately if d1 >= 880 || d2 >= 900).
 * Keeps CPU-bound 3D workloads (e.g. Minecraft at 100..450 pm GPU busy), CPU-saturated AAA crowd scenes
 * (d1 >= 880 || d2 >= 900), and desktop/UI bursts (!has_gpu_render) uncapped. */
struct sheng_game_knee_state {
    uint8_t duty;
    uint8_t active;
};

static inline int sheng_game_knee_update(
    struct sheng_game_knee_state *st,
    int enabled,
    int render_framing,
    uint32_t gpu_busy_pm,
    uint32_t d1_busy_pm,
    uint32_t d2_busy_pm)
{
    if (!st || !enabled) {
        if (st) {
            st->duty = 0u;
            st->active = 0u;
        }
        return 0;
    }
    if (!render_framing) {
        st->duty = st->duty > 2u ? (uint8_t)(st->duty - 2u) : 0u;
        if (st->duty <= 3u) st->active = 0u;
        return st->active ? 1 : 0;
    }
    /* Release/bypass immediately whenever P-cores saturate so CPU-bound AAA scenes never starve. */
    if (d1_busy_pm >= 880u || d2_busy_pm >= 900u) {
        st->duty = 0u;
        st->active = 0u;
        return 0;
    }
    const int want_on = st->active
        ? (gpu_busy_pm >= 720u)
        : (gpu_busy_pm >= 800u && d1_busy_pm < 750u && d2_busy_pm < 780u);
    if (want_on) {
        st->duty = (uint8_t)(st->duty + 2u > 16u ? 16u : st->duty + 2u);
    } else if (st->duty > 0u) {
        --st->duty;
    }
    if (!st->active && st->duty >= 10u) {
        st->active = 1u;
    } else if (st->active && st->duty <= 3u) {
        st->active = 0u;
    }
    return st->active ? 1 : 0;
}

/* SM8550 V/F efficiency-knee ceiling for truly GPU-bound (non-CPU-saturated) rendering.
 * Raised floors prevent crowd/scene stalls: d2 >= 2323.2 MHz (2515.2 < 88 C, 2323.2 >= 88 C),
 * d1 >= 1920.0 MHz (2054.4 < 88 C, 1920.0 >= 88 C). Extreme silicon protection remains governed
 * independently by sheng_thermal_domain_cap_khz (>= 98/100 C and TRAPPING/SLEEPING). */
static inline uint32_t sheng_game_knee_cap_khz(
    unsigned domain,
    uint32_t non_turbo_max_khz,
    int32_t domain_mc,
    int32_t p_hot_mc,
    int enabled,
    int game_knee_active)
{
    if (!enabled || !game_knee_active) return non_turbo_max_khz;
    int32_t eff_mc = domain_mc;
    if (p_hot_mc != THERMAL_NONE) {
        const int32_t adj = p_hot_mc - 4000;
        if (eff_mc == THERMAL_NONE || adj > eff_mc) eff_mc = adj;
    }
    if (domain == 2u) {
        if (non_turbo_max_khz < 2500000u) return non_turbo_max_khz;
        uint32_t cap = 2515200u;
        if (eff_mc != THERMAL_NONE && eff_mc >= 88000) cap = 2323200u;
        return cap < non_turbo_max_khz ? cap : non_turbo_max_khz;
    }
    if (domain == 1u) {
        if (non_turbo_max_khz < 2000000u) return non_turbo_max_khz;
        uint32_t cap = 2054400u;
        if (eff_mc != THERMAL_NONE && eff_mc >= 88000) cap = 1920000u;
        return cap < non_turbo_max_khz ? cap : non_turbo_max_khz;
    }
    return non_turbo_max_khz;
}

/* L3 efficiency-knee cap during truly GPU-bound rendering.
 * Returns 0 when uncapped; otherwise 1651.2 MHz (< 86 C) or 1536.0 MHz (>= 86 C) floor. */
static inline uint32_t sheng_game_knee_l3_cap_khz(
    int32_t p_hot_mc,
    int enabled,
    int game_knee_active)
{
    if (!enabled || !game_knee_active) return 0u;
    return (p_hot_mc != THERMAL_NONE && p_hot_mc >= 86000) ? 1536000u : 1651200u;
}

/* CPU mem_bcm DDR tier ceiling during truly GPU-bound rendering.
 * GPU DCVS independently votes DDR bandwidth via GMU HFI; capping CPU mem_bcm to tier 1
 * (34.4 GB/s without redundant ACV perfmode) reduces SoC/DDR heat while preserving tier 2
 * for pure CPU workloads and CPU-saturated scenes (game_knee_active == 0). */
static inline uint32_t sheng_game_knee_mem_bcm_max_tier(
    int enabled,
    int game_knee_active,
    uint32_t policy_max_tier)
{
    if (!enabled || !game_knee_active || policy_max_tier <= 1u) return policy_max_tier;
    return 1u;
}

/* Wave D P3-3: Sustained-3D thermal/ACV CPU mem_bcm cap decoupled from game_knee_active.
 * During heavy 3D rendering (render_framing != 0 && gpu_busy_pm >= 500), GPU DCVS independently
 * drives DDR bandwidth via GMU HFI (L8 peak BW table). When P-cores are saturated (>880/900 pm),
 * game_knee releases and CPU mem_bcm previously stayed pinned at tier 2 (68.8 GB/s + ACV=8 perfmode)
 * on 100% of active ticks even under SERIOUS thermal soak (>= 88 C / tl >= 2).
 * Latching tier 1 (34.4 GB/s, ACV=0) when hot (>= 88 C enter, < 84 C clear), DDR mem-thermal active,
 * or live_therm_level >= 2 eliminates redundant ACV perfmode heat soak while preserving full tier 2
 * for cold bursts, desktop UI, pure CPU workloads (!render_framing), and low-GPU 3D (< 500 pm). */
struct sheng_mem_bcm_cap_state {
    uint8_t hot_latch;
};

static inline uint32_t sheng_mem_bcm_effective_max_tier(
    struct sheng_mem_bcm_cap_state *st,
    int enabled,
    int render_framing,
    uint32_t gpu_busy_pm,
    int game_knee_active,
    int32_t p_hot_mc,
    int mem_thermal_active,
    uint32_t live_therm_level,
    uint32_t policy_max_tier)
{
    uint8_t hot = st ? st->hot_latch : 0u;
    if (p_hot_mc == THERMAL_NONE) {
        hot = 0u;
    } else if (p_hot_mc >= 88000) {
        hot = 1u;
    } else if (p_hot_mc < 84000) {
        hot = 0u;
    }
    if (st) st->hot_latch = hot;
    if (!enabled || policy_max_tier <= 1u) return policy_max_tier;
    if (game_knee_active) return 1u;
    if (render_framing && gpu_busy_pm >= 500u &&
        (hot != 0u || mem_thermal_active != 0 || live_therm_level >= 2u)) {
        return 1u;
    }
    return policy_max_tier;
}

/* Wave 1 P3-2: VDD_APC1 smooth anti-LMh soft cap decoupled from game_knee_active.
 * Active whenever sustained AAA GPU rendering is running (render_framing != 0 && gpu_busy_pm >= 500)
 * and P-cluster temperature reaches >= 86 C — even when P-cores are 100% saturated and game_knee
 * released — so EPSS votes stay below the SM8550 >2.6 GHz V/F cliff instead of slamming into
 * hardware LMh (which otherwise clips d1/d2 down to 940-1286 / 1363-1708 MHz).
 *   d2 (X3):      86..89.9 C -> 2515.2 MHz (L=131), 90..93.9 C -> 2323.2 MHz (L=121), >=94 C -> 2092.8 MHz (L=109)
 *   d1 (4xGold):  86..89.9 C -> 2188.8 MHz (L=114), 90..93.9 C -> 2054.4 MHz (L=107), >=94 C -> 1920.0 MHz (L=100)
 * Leaves pure CPU (!render_framing), 1T Minecraft (gpu_busy_pm < 500), desktop bursts, and d0 untouched. */
static inline uint32_t sheng_anti_lmh_cap_khz(
    unsigned domain,
    uint32_t non_turbo_max_khz,
    int32_t p_hot_mc,
    int enabled,
    int render_framing,
    uint32_t gpu_busy_pm)
{
    if (!enabled || !render_framing || gpu_busy_pm < 500u ||
        p_hot_mc == THERMAL_NONE || p_hot_mc < 86000)
        return non_turbo_max_khz;
    if (domain == 2u) {
        if (non_turbo_max_khz < 2500000u) return non_turbo_max_khz;
        uint32_t cap = 2515200u;
        if (p_hot_mc >= 94000) cap = 2092800u;
        else if (p_hot_mc >= 90000) cap = 2323200u;
        return cap < non_turbo_max_khz ? cap : non_turbo_max_khz;
    }
    if (domain == 1u) {
        if (non_turbo_max_khz < 2000000u) return non_turbo_max_khz;
        uint32_t cap = 2188800u;
        if (p_hot_mc >= 94000) cap = 1920000u;
        else if (p_hot_mc >= 90000) cap = 2054400u;
        return cap < non_turbo_max_khz ? cap : non_turbo_max_khz;
    }
    return non_turbo_max_khz;
}

/* Automatic PMIC thermal charging-bypass policy (via Xiaomi XM_PROP_SMART_CHG 0x70).
 * Manual user_limit_pct (> 0) always takes precedence and clears automatic bypass state.
 * Otherwise, when on external power with SoC >= 60% and max SoC temp >= 80 C, returns 60%
 * (SHENG_BATTMGR_CHARGE_LIMIT_MIN, constant to avoid GLINK chatter) so PMIC halts 90 W fast
 * charge pumps and powers VSYS directly from the adapter across the full 60..100% high-heat
 * fast-charge band while leaving normal desktop 90 W charging (< 75 C) uninterrupted;
 * exits with 10 C / 2% hysteresis when SoC < 58% or temp < 70 C. */
typedef struct {
    uint8_t active;
    uint8_t hot_pending;
    uint64_t hot_since_ms;
} ShengBatteryThermalBypass;

/* Gated automatic PMIC thermal charging-bypass policy (via XM_PROP_SMART_CHG 0x70).
 * Manual user_limit_pct (> 0) always wins and clears state.
 * Requires external power, SoC >= 60%, sustained max SoC temp >= 80 C for >= 30 s, and
 * (when battery temp is available) battery temp >= 40 C so transient CPU launch spikes on
 * a cool battery never halt fast charging. Exits with hysteresis when SoC < 58%, max SoC
 * temp < 70 C, or battery temp < 36 C. */
static inline uint32_t sheng_battery_thermal_bypass_step(
    ShengBatteryThermalBypass *st,
    int enabled,
    uint32_t user_limit_pct,
    int external_connected,
    int soc_pct,
    int32_t max_soc_mc,
    int32_t batt_temp_mc,
    uint64_t now_ms)
{
    if (!st) return user_limit_pct;
    if (user_limit_pct != 0u) {
        st->active = 0u;
        st->hot_pending = 0u;
        st->hot_since_ms = 0u;
        return user_limit_pct;
    }
    if (!enabled || !external_connected || soc_pct < 0 || max_soc_mc == THERMAL_NONE) {
        st->active = 0u;
        st->hot_pending = 0u;
        st->hot_since_ms = 0u;
        return 0u;
    }
    if (!st->active) {
        const int batt_hot = (batt_temp_mc == THERMAL_NONE) || (batt_temp_mc >= 40000);
        if (soc_pct >= 60 && max_soc_mc >= 80000 && batt_hot) {
            if (!st->hot_pending) {
                st->hot_pending = 1u;
                st->hot_since_ms = now_ms;
            } else if (now_ms >= st->hot_since_ms && now_ms - st->hot_since_ms >= 30000u) {
                st->active = 1u;
                st->hot_pending = 0u;
            }
        } else {
            st->hot_pending = 0u;
            st->hot_since_ms = 0u;
        }
    } else {
        if (soc_pct < 58 || max_soc_mc < 70000 ||
            (batt_temp_mc != THERMAL_NONE && batt_temp_mc < 36000)) {
            st->active = 0u;
            st->hot_pending = 0u;
            st->hot_since_ms = 0u;
        }
    }
    return st->active ? 60u : 0u;
}

/* Extended automatic PMIC thermal charging-bypass policy (via XM_PROP_SMART_CHG 0x70).
 * Keeps manual user_limit_pct precedence and existing SoC >= 80 C + batt >= 40 C gaming protection,
 * while also engaging hardware bypass (when SoC >= 60%) on sustained charging heat:
 *   virtual_skin_mc >= 44.0 C OR batt_temp_mc >= 45.0 C for >= 30 s.
 * Exits with hysteresis when SoC < 58% or all active thermal triggers have cooled below exit bounds
 * (SoC < 70 C or batt < 36 C, virtual_skin < 40 C, and batt < 41 C). */
static inline uint32_t sheng_battery_thermal_bypass_step_v2(
    ShengBatteryThermalBypass *st,
    int enabled,
    uint32_t user_limit_pct,
    int external_connected,
    int soc_pct,
    int32_t max_soc_mc,
    int32_t batt_temp_mc,
    int32_t virtual_skin_mc,
    uint64_t now_ms)
{
    if (!st) return user_limit_pct;
    if (user_limit_pct != 0u) {
        st->active = 0u;
        st->hot_pending = 0u;
        st->hot_since_ms = 0u;
        return user_limit_pct;
    }
    if (!enabled || !external_connected || soc_pct < 0 ||
        (max_soc_mc == THERMAL_NONE && batt_temp_mc == THERMAL_NONE && virtual_skin_mc == THERMAL_NONE)) {
        st->active = 0u;
        st->hot_pending = 0u;
        st->hot_since_ms = 0u;
        return 0u;
    }
    if (!st->active) {
        const int soc_hot = (max_soc_mc != THERMAL_NONE) && (max_soc_mc >= 80000) &&
                            ((batt_temp_mc == THERMAL_NONE) || (batt_temp_mc >= 40000));
        const int charge_hot = ((virtual_skin_mc != THERMAL_NONE) && (virtual_skin_mc >= 44000)) ||
                               ((batt_temp_mc != THERMAL_NONE) && (batt_temp_mc >= 45000));
        if (soc_pct >= 60 && (soc_hot || charge_hot)) {
            if (!st->hot_pending) {
                st->hot_pending = 1u;
                st->hot_since_ms = now_ms;
            } else if (now_ms >= st->hot_since_ms && now_ms - st->hot_since_ms >= 30000u) {
                st->active = 1u;
                st->hot_pending = 0u;
            }
        } else {
            st->hot_pending = 0u;
            st->hot_since_ms = 0u;
        }
    } else {
        const int soc_cool = (max_soc_mc == THERMAL_NONE) || (max_soc_mc < 70000) ||
                             ((batt_temp_mc != THERMAL_NONE) && (batt_temp_mc < 36000));
        const int skin_cool = (virtual_skin_mc == THERMAL_NONE) || (virtual_skin_mc < 40000);
        const int batt_cool = (batt_temp_mc == THERMAL_NONE) || (batt_temp_mc < 41000);
        if (soc_pct < 58 || (soc_cool && skin_cool && batt_cool)) {
            st->active = 0u;
            st->hot_pending = 0u;
            st->hot_since_ms = 0u;
        }
    }
    return st->active ? 60u : 0u;
}

static inline uint32_t sheng_battery_thermal_bypass_update(
    uint8_t *active,
    int enabled,
    uint32_t user_limit_pct,
    int external_connected,
    int soc_pct,
    int32_t max_soc_mc)
{
    if (!active) return user_limit_pct;
    if (user_limit_pct != 0u) {
        *active = 0u;
        return user_limit_pct;
    }
    if (!enabled || !external_connected || soc_pct < 0 || max_soc_mc == THERMAL_NONE) {
        *active = 0u;
        return 0u;
    }
    if (!*active) {
        if (soc_pct >= 60 && max_soc_mc >= 80000) *active = 1u;
    } else {
        if (soc_pct < 58 || max_soc_mc < 70000) *active = 0u;
    }
    return *active ? 60u : 0u;
}

/* R6: LMh/load-reactive Gold (d1) anti-overvoltage cap protecting Prime X3 (d2) on shared VDD_APC1.
 * During active framing when Prime X3 (d2) is loaded (>= 750 pm), 4 busy Gold cores voting 2.80 GHz
 * blow VDD_APC1's HW LMh power/current budget and clip BOTH d1 (down to 1920-2188 MHz) and d2 (down
 * to 2227-2592 MHz). Capping d1 to a healthy 2188.8-2457.6 MHz ceiling (strict floor >= 2188.8 MHz)
 * avoids the 2.80 GHz over-voltage cliff without ever starving Server/C2/WindowServer. */
/* R11/cd88bh: Efficiency-knee cap for A510 (d0) during active framing/gold_shed so 3xA510 avoids
 * the 1785-2016 MHz V^2*f cliff without starving spilled MT game threads (idle_beside_excess E).
 * Unclipped framing caps d0 <= 1536.0 MHz; active d2 clipping trims d0 to >= 1344.0 MHz (exact
 * SM8550 A510 LUT step, never crushed down to 902-1017 MHz), preserving gEFloorKHz (>= 768 MHz). */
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
    uint32_t cap = (d2_severe_clip || d2_clipped || p_lmh_active) ? 1344000u : 1536000u;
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
    uint64_t mt_sat_ns;
    uint64_t mt_hold_ns;
};

static inline uint32_t sheng_gold_shed_update_ex(
    struct sheng_gold_shed_state *st,
    unsigned shed_mode,
    int ready,
    int framing,
    uint32_t d2_busy_pm,
    int d2_clipped,
    int d2_stage2_clip,
    unsigned d1_hot_cores,
    uint32_t pressure_level,
    uint64_t dt_ns,
    uint32_t gpu_busy_pm,
    uint32_t d1_sum_busy_pm)
{
    if (!st) return SHENG_CPU_MASK_ALL;
    if (shed_mode == 0u || !ready || pressure_level >= 3u) {
        st->active = 0u;
        st->stage2_clip_armed = 0u;
        st->hold_ns = 0ull;
        st->stage2_clip_ns = 0ull;
        st->stage2_hold_ns = 0ull;
        st->mt_sat_ns = 0ull;
        st->mt_hold_ns = 0ull;
        return SHENG_CPU_MASK_ALL;
    }
    /* Auto-release cpu6 parking (restore 0xFF = all 4 Gold + 1 Prime + 3 E) when multi-threaded
     * AAA rendering saturates Gold cores (gpu_busy_pm >= 500 AND >= 3 hot Gold cores or >= 2.4 full
     * Gold cores demanded for >= 40 ms). Once released, hold 0xFF for 1.5 s while gpu_busy_pm >= 450
     * and >= 2.0 full Gold cores remain demanded so spreading work across 4 Gold cores never ping-pongs.
     * 1T CPU-bound 3D games (gpu_busy_pm < 500, e.g. Minecraft) keep 0xBF shedding intact; manual
     * forced Mode 2 still honors the user's explicit override. */
    if (shed_mode != 2u) {
        if (st->mt_hold_ns > 0ull) {
            if (framing && gpu_busy_pm >= 450u && (d1_hot_cores >= 3u || d1_sum_busy_pm >= 2000u)) {
                st->mt_hold_ns = 1500000000ull;
            } else {
                st->mt_hold_ns = st->mt_hold_ns > dt_ns ? st->mt_hold_ns - dt_ns : 0ull;
            }
        } else {
            if (framing && gpu_busy_pm >= 500u && (d1_hot_cores >= 3u || d1_sum_busy_pm >= 2400u)) {
                if (dt_ns >= 40000000ull - st->mt_sat_ns) {
                    st->mt_sat_ns = 0ull;
                    st->mt_hold_ns = 1500000000ull;
                } else {
                    st->mt_sat_ns += dt_ns;
                }
            } else {
                st->mt_sat_ns = st->mt_sat_ns > dt_ns ? st->mt_sat_ns - dt_ns : 0ull;
            }
        }
        if (st->mt_hold_ns > 0ull) {
            st->active = 0u;
            st->stage2_clip_armed = 0u;
            st->hold_ns = 0ull;
            st->stage2_clip_ns = 0ull;
            st->stage2_hold_ns = 0ull;
            return SHENG_CPU_MASK_ALL;
        }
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
    return sheng_gold_shed_update_ex(st, shed_mode, ready, framing, d2_busy_pm,
                                     d2_clipped, d2_stage2_clip, d1_hot_cores,
                                     pressure_level, dt_ns, 0u, 0u);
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
