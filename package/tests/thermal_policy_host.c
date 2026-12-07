/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for ThermalPolicy.h (CPU E-first thermal shedding, ACK high-temp curves,
 * DDR mem-thermal hysteresis, GPU DCVS activeFloor/thermal-ceiling precedence, and Prime CPU 7 scheduling rules). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "ThermalPolicy.h"

static void test_cpu_thermal_caps(void)
{
    /* SM8550 non-turbo max kHz: d0=2016000, d1=2803200, d2=2956800, e_floor=768000. */
    assert(sheng_thermal_domain_cap_pct(0, 70000, 79999, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(1, 97999, 97999, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(2, 99999, 99999, 0, 0, 1, 0) == 100u);

    /* R10: E-cluster (d0, separate VDD_APC0 rail) decoupled from VDD_APC1 p_lmh_active and mild p_hot_mc < 95 C. */
    assert(sheng_thermal_domain_cap_pct(0, 65000, 84999, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 94999, 0, 1, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(0, 89999, 94999, 0, 1, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(0, 90000, 75000, 0, 0, 1, 0) == 89u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 95000, 0, 0, 1, 0) == 89u);
    assert(sheng_thermal_domain_cap_pct(0, 94000, 75000, 0, 0, 1, 0) == 83u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 98000, 0, 0, 1, 0) == 83u);
    assert(sheng_thermal_domain_cap_pct(0, 98000, 75000, 0, 0, 1, 0) == 73u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 102000, 0, 0, 1, 0) == 73u);

    /* Monotonicity across 60..115 C for d1 and d2. */
    uint32_t prev1 = 100u, prev2 = 100u;
    for (int32_t mc = 60000; mc <= 115000; mc += 500) {
        const uint32_t p1 = sheng_thermal_domain_cap_pct(1, mc, mc, 0, 0, 1, 0);
        const uint32_t p2 = sheng_thermal_domain_cap_pct(2, mc, mc, 0, 0, 1, 0);
        assert(p1 <= prev1 && p1 >= 65u);
        assert(p2 <= prev2 && p2 >= 65u);
        prev1 = p1;
        prev2 = p2;
    }
    assert(sheng_thermal_domain_cap_pct(1, 98000, 98000, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(1, 106000, 106000, 0, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(2, 100000, 100000, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(2, 107000, 107000, 0, 0, 1, 0) == 65u);

    /* DDR mem-thermal hysteresis (90 C trip, < 85 C clear). */
    int mem_active = 0;
    sheng_thermal_mem_update(&mem_active, 89999);
    assert(mem_active == 0);
    sheng_thermal_mem_update(&mem_active, 90000);
    assert(mem_active == 1);
    sheng_thermal_mem_update(&mem_active, 85000);
    assert(mem_active == 1);
    assert(sheng_thermal_domain_cap_pct(1, 80000, 80000, 0, 0, 1, mem_active) == 85u);
    assert(sheng_thermal_domain_cap_pct(2, 80000, 80000, 0, 0, 1, mem_active) == 85u);
    assert(sheng_thermal_domain_cap_pct(0, 70000, 75000, 0, 0, 1, mem_active) == 66u);
    sheng_thermal_mem_update(&mem_active, 84999);
    assert(mem_active == 0);

    /* E-cluster never drops below spinlock-safe gEFloorKHz even under TRAPPING (3) or SLEEPING (4). */
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 108000, 108000, 3, 1, 1, 1) == 768000u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 110000, 110000, 4, 1, 1, 1) == 768000u);
    assert(sheng_thermal_domain_cap_pct(1, 80000, 80000, 3, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(2, 80000, 80000, 3, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(1, 80000, 80000, 4, 0, 1, 0) == 50u);
    assert(sheng_thermal_domain_cap_pct(2, 80000, 80000, 4, 0, 1, 0) == 50u);

    /* Verify d0 kHz headroom on 2016 MHz LUT: 100% < 95 C, 89% -> 1794.24 (>= 1785.6), 83% -> 1673.28 (>= 1670.4), 73% -> 1471.68 (>= 1459.2). */
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 65000, 90000, 0, 1, 1, 0) == 2016000u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 65000, 95000, 0, 0, 1, 0) == 1794240u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 65000, 98000, 0, 0, 1, 0) == 1673280u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 65000, 102000, 0, 0, 1, 0) == 1471680u);
}

static void test_gpu_thermal_and_dcvs(void)
{
    static const uint32_t kGpuMHz[9] = {0, 220, 295, 348, 401, 475, 550, 615, 680};
    struct sheng_gpu_thermal_state st = {0};

    /* Progressive GPU thermal ceiling with 2 C hysteresis: 88/92/96 C. */
    assert(sheng_gpu_thermal_cap_level(&st, 87999, 0, 8, 1) == 8u && st.tier == 0u);
    assert(sheng_gpu_thermal_cap_level(&st, 88000, 0, 8, 1) == 7u && st.tier == 1u);
    assert(sheng_gpu_thermal_cap_level(&st, 86500, 0, 8, 1) == 7u && st.tier == 1u);
    assert(sheng_gpu_thermal_cap_level(&st, 92000, 0, 8, 1) == 6u && st.tier == 2u);
    assert(sheng_gpu_thermal_cap_level(&st, 96000, 0, 8, 1) == 4u && st.tier == 3u);
    assert(sheng_gpu_thermal_cap_level(&st, 94500, 0, 8, 1) == 4u && st.tier == 3u);
    assert(sheng_gpu_thermal_cap_level(&st, 93900, 0, 8, 1) == 6u && st.tier == 2u);
    assert(sheng_gpu_thermal_cap_level(&st, 85900, 0, 8, 1) == 8u && st.tier == 0u);

    /* TRAPPING -> level 4; SLEEPING -> level 1 even when progressive thermal_enabled=0. */
    assert(sheng_gpu_thermal_cap_level(&st, 70000, 3, 8, 1) == 4u);
    assert(sheng_gpu_thermal_cap_level(&st, 70000, 4, 8, 1) == 1u);
    assert(sheng_gpu_thermal_cap_level(&st, 70000, 4, 8, 0) == 1u);

    /* CPU-bound 1524x1016 (display_bound=0, 30% busy at 680 MHz -> need=408 MHz): steps down after 4 windows. */
    unsigned cur = 8u, down = 0u;
    for (unsigned step = 0; step < 4u; ++step) {
        struct sheng_gpu_dcvs_decision d = sheng_gpu_dcvs_decide(
            kGpuMHz, 8, cur, 3, 4, 8, down, 0, 4800000ull, 16000000ull, 0, 408, 408, 0, 1, 1, 0, 0, 0);
        cur = d.want;
        down = d.down;
    }
    assert(cur == 7u); /* stepped down from 680 -> 615 MHz instead of staying locked at 680 */

    /* Active floor 4 (401 MHz) holds when lightActive=1. */
    struct sheng_gpu_dcvs_decision d_floor = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 3, 3, 4, 8, 0, 0, 640000ull, 16000000ull, 0, 30, 30, 0, 1, 1, 0, 0, 0);
    assert(d_floor.want == 4u);

    /* Moderate 78% busy does NOT panic-jump to 680 MHz (tracks need smoothly). */
    struct sheng_gpu_dcvs_decision d_mod = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 4, 3, 4, 8, 0, 0, 12500000ull, 16000000ull, 0, 480, 480, 0, 1, 1, 0, 0, 0);
    assert(d_mod.want < 8u);

    /* GPU-bound 3K (> 85% busy) jumps to 680 MHz immediately in 1 window. */
    struct sheng_gpu_dcvs_decision d_sat = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 4, 3, 4, 8, 0, 0, 14000000ull, 16000000ull, 0, 625, 625, 0, 1, 1, 0, 0, 0);
    assert(d_sat.want == 8u && d_sat.reason == 1u);

    /* Thermal ceiling ALWAYS overrides floor, touch_boost, and wake_boost. */
    struct sheng_gpu_dcvs_decision d_cap = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 8, 8, 8, 4, 0, 0, 14000000ull, 16000000ull, 40000000ull, 680, 680, 0, 1, 1, 1, 1, 1);
    assert(d_cap.want == 4u);
    struct sheng_gpu_dcvs_decision d_sleep = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 8, 8, 8, 1, 0, 0, 14000000ull, 16000000ull, 40000000ull, 680, 680, 0, 1, 1, 1, 1, 1);
    assert(d_sleep.want == 1u);
}

static void test_snapshot_freshness(void)
{
    /* Exact / age <= max_age: fresh. */
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 7000000000ull, 2000000000ull) == 1);
    /* Stale (> max_age): rejected. */
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 7000000001ull, 2000000000ull) == 0);
    /* Small forward timestamp skew (sampler published concurrently after reader read clock): fresh <= 100 ms, rejected > 100 ms. */
    assert(sheng_thermal_snapshot_fresh(1, 5050000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5100000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5100000001ull, 5000000000ull, 2000000000ull) == 0);
    /* Missing sample_count or sample_ns: rejected. */
    assert(sheng_thermal_snapshot_fresh(0, 5000000000ull, 5000000000ull, 2000000000ull) == 0);
    assert(sheng_thermal_snapshot_fresh(1, 0ull, 5000000000ull, 2000000000ull) == 0);
}

static void test_d0_framing_cap(void)
{
    const uint32_t d0_max = 2016000u, e_floor = 768000u;
    /* Disabled, non-framing without gold_shed, or low d2 busy (< 500): uncapped 2016 MHz. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 0, 1, 950u, 1, 1, 1, 1u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 0, 950u, 1, 1, 1, 0u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 499u, 1, 1, 1, 1u) == d0_max);
    /* Normal unclipped framing (or latched gold_shed): 1344 MHz efficiency knee. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 0, 0, 0, 1u) == 1344000u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 0, 950u, 0, 0, 0, 1u) == 1344000u);
    /* Active d2 clipping or p_lmh_active: immediate 1017.6 MHz shed. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 1, 0, 0, 1u) == 1017600u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 0, 0, 1, 1u) == 1017600u);
    /* Severe d2 clip (< 92%): immediate 902.4 MHz shed, never violating spinlock-safe e_floor. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 1, 1, 1, 1u) == 902400u);
    assert(sheng_d0_framing_cap_khz(d0_max, 960000u, 1, 1, 950u, 1, 1, 1, 1u) == 960000u);
}

static void test_d1_lmh_cap(void)
{
    const uint32_t d1_max = 2803200u;
    /* Disabled, non-framing without gold_shed, or low d2 busy (< 500): never caps d1. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 0, 1, 950u, 1, 4u, 95000, 1u) == d1_max);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 0, 950u, 1, 4u, 95000, 0u) == d1_max);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 499u, 1, 4u, 95000, 1u) == d1_max);
    /* Brief !framing while gold_shed is still latched must NOT leak d1 back to 2803.2 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 0, 950u, 0, 1u, 80000, 1u) == 2323200u);
    /* R11: Stage-1 (0xBFu) or Stage-2 (0x9Fu) with active d2_clipped trims d1 1 OPP to 2054.4 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 1, 3u, 88000, 1u) == 2054400u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 1, 2u, 88000, 2u) == 2054400u);
    /* Framing + busy d2 (>= 500), cool + <= 1 hot Gold core + unclipped + no gold_shed: stays at 2803.2 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 84000, 0u) == d1_max);
    /* Unclipped gold_shed: <= 1 hot Gold core stays capped <= 2323.2 (cool) / 2188.8 (>= 85 C). */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 80000, 1u) == 2323200u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 85000, 1u) == 2188800u);
    /* <= 1 hot Gold core at >= 90 C (no gold_shed): trims 2.80 GHz over-voltage corner to 2457.6 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 90000, 0u) == 2457600u);
    /* 2 hot Gold cores cool -> base 2323.2 MHz; at >= 85 C -> tight 2188.8 MHz. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 550u, 0, 2u, 80000, 0u) == 2323200u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 550u, 0, 2u, 85000, 0u) == 2188800u);
    /* Without gold_shed: >= 3 hot Gold cores OR d2_clipped -> strict 2188.8 MHz floor. */
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 600u, 0, 3u, 75000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 500u, 1, 1u, 75000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 1785600u, 1, 1, 950u, 1, 4u, 95000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 0u, 1, 1, 950u, 0, 2u, 82000, 0u) == 2323200u);
}

static void test_gold_shed_policy(void)
{
    struct sheng_gold_shed_state st = {0, 0, 0, 0, 0};

    /* Disabled or not ready: never parks A710 cores. */
    assert(sheng_gold_shed_update(&st, 0u, 1, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);
    assert(sheng_gold_shed_update(&st, 1u, 0, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);

    /* Framing + low d2 busy (< 500) or <= 2 hot Gold cores unclipped: stays 0xFF. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 499u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 0, 0, 2u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);

    /* Mode 1 (default 0xBFu-primary): enters Stage-1 (0xBFu, parks cpu6). */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 900u, 0, 0, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);

    /* Mild/normal clipping (d2_stage2_clip=0): stays in Stage-1 (0xBFu) indefinitely, never escalates to 0x9Fu. */
    for (int i = 0; i < 200; ++i) {
        assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 0, 3u, 0u, 8000000ull) == SHENG_CPU_MASK_SHED_A710_1);
        assert(st.active == 1u);
    }

    /* Single deep-clip sample after a 900 ms late wake ONLY arms; does NOT escalate on 1 sample! */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 900000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.stage2_clip_armed == 1u && st.stage2_clip_ns == 0ull);
    /* Deep clipping (< 87% d2) for 799 ms stays Stage-1; crossing 800 ms escalates to last-resort Stage-2 (0x9Fu)! */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 799000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 1000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_clip_armed == 0u && st.stage2_hold_ns == 1500000000ull);

    /* Stage-2 refreshes 1.5 s hold ONLY on actual clipping, and ALWAYS relaxes cleanly to Stage-1 (0xBFu)
     * after 1.5 s unclipped (never trapped in 0x9Fu during static or light dynamic)! */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 0, 2u, 0u, 500000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.stage2_hold_ns == 1500000000ull);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 0, 0, 2u, 0u, 1499999999ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 0, 0, 2u, 0u, 1ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);

    /* Adaptive Stage-2 exit-grace decay: alternating d2_busy < 400 and >= 400 while unclipped
     * MUST keep decaying stage2_hold_ns and relax 0x9Fu -> 0xBFu at 1.5 s total without freezing,
     * while continuous 1.0 s exit grace still restores 0xFFu cleanly. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.stage2_clip_armed == 1u);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1500000000ull && st.hold_ns == 1000000000ull);
    /* 800 ms at d2_busy=390 (< 400): both hold_ns (200 ms left) and stage2_hold_ns (700 ms left) decay. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 390u, 0, 0, 2u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 200000000ull && st.stage2_hold_ns == 700000000ull);
    /* 200 ms at d2_busy=450 unclipped: hold_ns refreshes to 1.0 s, stage2_hold_ns decays to 500 ms. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 450u, 0, 0, 2u, 0u, 200000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 1000000000ull && st.stage2_hold_ns == 500000000ull);
    /* 499 ms + 1 ms at d2_busy=390: reaches 1.5 s total unclipped -> relaxes cleanly 0x9Fu -> 0xBFu! */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 390u, 0, 0, 2u, 0u, 499000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1000000ull);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 390u, 0, 0, 2u, 0u, 1000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.stage2_hold_ns == 0ull && st.hold_ns == 500000000ull);
    /* Refresh hold back to 1.0 s before testing full 1.0 s Stage-1 -> 0xFFu exit grace. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 0, 0, 2u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);

    /* Continuous 1.0 s !framing exit grace from fresh Stage-2 still restores 0xFFu directly at 1.0 s. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1500000000ull && st.hold_ns == 1000000000ull);
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 600000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 400000000ull && st.stage2_hold_ns == 900000000ull);
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 400000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.hold_ns == 0ull && st.stage2_hold_ns == 0ull);
    /* Re-enter Stage-1 for the Stage-1 exit grace check below. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 900u, 0, 0, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);

    /* Exit grace: !framing decays 1.0 s hold smoothly; full 1.0 s decay restores 0xFFu. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 600000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 400000000ull);
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 400000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.hold_ns == 0ull);

    /* Mode 3 (fixed Stage-1): NEVER escalates to 0x9Fu even under > 1.6 s deep clipping! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    for (int i = 0; i < 120; ++i) {
        assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
        assert(st.active == 1u);
    }

    /* Mode 2 (forced Stage-2 0x9Fu) + PR #171 TRAPPING (pressure >= 3) restores 0xFFu IMMEDIATELY. */
    assert(sheng_gold_shed_update(&st, 2u, 1, 1, 750u, 1, 0, 1u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u);
    assert(sheng_gold_shed_update(&st, 2u, 1, 1, 950u, 1, 1, 4u, 3u, 8000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.stage2_clip_armed == 0u && st.hold_ns == 0ull && st.stage2_clip_ns == 0ull && st.stage2_hold_ns == 0ull);

    /* Overflow-safety: armed deep-clip sample with UINT64_MAX dt_ns escalates cleanly without wraparound. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.stage2_clip_armed == 1u);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, UINT64_MAX) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_clip_armed == 0u);
}

int main(void)
{
    test_cpu_thermal_caps();
    test_d0_framing_cap();
    test_d1_lmh_cap();
    test_gold_shed_policy();
    test_gpu_thermal_and_dcvs();
    test_snapshot_freshness();
    printf("PASS: thermal_policy_host (CPU E-first shedding, ACK P curves, gold shed, DDR hyst, GPU DCVS & thermal ceiling)\n");
    return 0;
}
