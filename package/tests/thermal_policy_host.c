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

static void test_render_workload_policy(void)
{
    struct sheng_render_workload_state st = {0, 0};

    /* Pure WindowServer desktop framing (has_gpu_render=0): NEVER triggers even with high GPU busy. */
    for (int i = 0; i < 20; ++i) {
        assert(sheng_render_workload_update(&st, 1, 0, 1, 500u) == 0);
    }
    assert(st.active == 0u && st.duty == 0u);

    /* Desktop non-WS GPU client (ControlCenter/Music/Chrome): occasional 1-of-6 Prime hits (~16% duty)
     * and low GPU busy (120 pm) MUST NOT engage sustained render mode! */
    for (int i = 0; i < 60; ++i) {
        const int hit = (i % 6 == 0) ? 1 : 0;
        assert(sheng_render_workload_update(&st, 1, 1, hit, 120u) == 0);
    }
    assert(st.active == 0u);

    /* Sustained CPU-bound 3D renderer (low GPU busy 100 pm, Prime role==3): engages after 5 ticks (40 ms). */
    st.duty = 0u;
    st.active = 0u;
    for (int i = 0; i < 4; ++i) {
        assert(sheng_render_workload_update(&st, 1, 1, 1, 100u) == 0);
    }
    assert(sheng_render_workload_update(&st, 1, 1, 1, 100u) == 1);
    assert(st.active == 1u && st.duty == 10u);
    /* Saturates at 16 and survives a brief 4-tick fence wait without dropping out. */
    for (int i = 0; i < 4; ++i) assert(sheng_render_workload_update(&st, 1, 1, 1, 100u) == 1);
    assert(st.duty == 16u);
    for (int i = 0; i < 4; ++i) assert(sheng_render_workload_update(&st, 1, 1, 0, 50u) == 1);
    assert(st.active == 1u && st.duty == 12u);

    /* Leaving game (has_gpu_render=0) decays smoothly (-2/tick) to exit at duty <= 3. */
    for (int i = 0; i < 4; ++i) assert(sheng_render_workload_update(&st, 1, 0, 0, 0u) == 1);
    assert(st.duty == 4u);
    assert(sheng_render_workload_update(&st, 1, 0, 0, 0u) == 0);
    assert(st.active == 0u && st.duty == 2u);

    /* GPU-heavy multi-threaded 3D game (gpu_busy_pm >= 250, prime_is_render=0): engages immediately on tick 1
     * and holds hysteresis down to gpu_busy_pm >= 200. */
    st.duty = 0u;
    st.active = 0u;
    assert(sheng_render_workload_update(&st, 1, 1, 0, 249u) == 0);
    assert(sheng_render_workload_update(&st, 1, 1, 0, 250u) == 1);
    assert(st.active == 1u && st.duty == 16u);
    assert(sheng_render_workload_update(&st, 1, 1, 0, 200u) == 1);
    assert(st.active == 1u && st.duty == 16u);
}

static void test_d0_framing_cap(void)
{
    const uint32_t d0_max = 2016000u, e_floor = 768000u;
    /* Disabled, non-framing without gold_shed, or low d2 busy (< 500): uncapped 2016 MHz. */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 0, 1, 950u, 1, 1, 1, 1u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 0, 950u, 1, 1, 1, 0u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 499u, 1, 1, 1, 1u) == d0_max);
    /* Normal unclipped framing (or latched gold_shed): 1536.0 MHz efficiency knee (below 1785-2016 MHz cliff). */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 0, 0, 0, 1u) == 1536000u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 0, 950u, 0, 0, 0, 1u) == 1536000u);
    /* Active d2 clipping, severe clip, or p_lmh_active: floor stays >= 1344.0 MHz (never crushed to 902-1017 MHz). */
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 1, 0, 0, 1u) == 1344000u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 0, 0, 1, 1u) == 1344000u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 1, 1, 1, 1u) == 1344000u);
    assert(sheng_d0_framing_cap_khz(d0_max, 1459200u, 1, 1, 950u, 1, 1, 1, 1u) == 1459200u);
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
    struct sheng_gold_shed_state st = {0};

    /* Disabled or not ready: never parks A710 cores. */
    assert(sheng_gold_shed_update(&st, 0u, 1, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);
    assert(sheng_gold_shed_update(&st, 1u, 0, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);

    /* Framing + low d2 busy (< 500) or <= 2 hot Gold cores unclipped: stays 0xFF. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 499u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 0, 0, 2u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);

    /* Mode 1 (R12 default, fixed Stage-1 0xBFu): enters Stage-1 (parks cpu6, 3 Gold + 1 Prime)
     * and NEVER escalates to 0x9Fu even under > 1.9 s sustained deep clipping! */
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 900u, 0, 0, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);
    for (int i = 0; i < 120; ++i) {
        assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
        assert(st.active == 1u && st.stage2_clip_armed == 0u && st.stage2_clip_ns == 0ull);
    }

    /* Exit grace on default Mode 1: !framing decays 1.0 s hold smoothly; full 1.0 s decay restores 0xFFu. */
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 600000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 400000000ull);
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 400000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.hold_ns == 0ull);

    /* Mode 3 (opt-in adaptive 0xBFu <-> 0x9Fu): enters Stage-1 (0xBFu), stays 0xBFu under mild clipping. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 900u, 0, 0, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);
    for (int i = 0; i < 200; ++i) {
        assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 0, 3u, 0u, 8000000ull) == SHENG_CPU_MASK_SHED_A710_1);
        assert(st.active == 1u);
    }

    /* Mode 3: Single deep-clip sample after a 900 ms late wake ONLY arms; does NOT escalate on 1 sample! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 900000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.stage2_clip_armed == 1u && st.stage2_clip_ns == 0ull);
    /* Deep clipping (< 87% d2) for 799 ms stays Stage-1; crossing 800 ms escalates to last-resort Stage-2 (0x9Fu)! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 799000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 1000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_clip_armed == 0u && st.stage2_hold_ns == 1500000000ull);

    /* Mode 3 Stage-2 refreshes 1.5 s hold ONLY on actual clipping, and ALWAYS relaxes cleanly to Stage-1 (0xBFu)
     * after 1.5 s unclipped! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 0, 2u, 0u, 500000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.stage2_hold_ns == 1500000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 0, 0, 2u, 0u, 1499999999ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 0, 0, 2u, 0u, 1ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);

    /* Mode 3 adaptive Stage-2 exit-grace decay: alternating d2_busy < 400 and >= 400 while unclipped
     * MUST keep decaying stage2_hold_ns and relax 0x9Fu -> 0xBFu at 1.5 s total without freezing,
     * while continuous 1.0 s exit grace still restores 0xFFu cleanly. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.stage2_clip_armed == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1500000000ull && st.hold_ns == 1000000000ull);
    /* 800 ms at d2_busy=390 (< 400): both hold_ns (200 ms left) and stage2_hold_ns (700 ms left) decay. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 200000000ull && st.stage2_hold_ns == 700000000ull);
    /* 200 ms at d2_busy=450 unclipped: hold_ns refreshes to 1.0 s, stage2_hold_ns decays to 500 ms. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 450u, 0, 0, 2u, 0u, 200000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 1000000000ull && st.stage2_hold_ns == 500000000ull);
    /* 499 ms + 1 ms at d2_busy=390: reaches 1.5 s total unclipped -> relaxes cleanly 0x9Fu -> 0xBFu! */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 499000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 1000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.stage2_hold_ns == 0ull && st.hold_ns == 500000000ull);
    /* Continuous 1.0 s !framing exit grace from fresh Stage-2 still restores 0xFFu directly at 1.0 s. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1500000000ull && st.hold_ns == 1000000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 0, 100u, 0, 0, 0u, 0u, 600000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 400000000ull && st.stage2_hold_ns == 900000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 0, 100u, 0, 0, 0u, 0u, 400000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.hold_ns == 0ull && st.stage2_hold_ns == 0ull);

    /* Mode 2 (forced Stage-2 0x9Fu) + PR #171 TRAPPING (pressure >= 3) restores 0xFFu IMMEDIATELY. */
    assert(sheng_gold_shed_update(&st, 2u, 1, 1, 750u, 1, 0, 1u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u);
    assert(sheng_gold_shed_update(&st, 2u, 1, 1, 950u, 1, 1, 4u, 3u, 8000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.stage2_clip_armed == 0u && st.hold_ns == 0ull && st.stage2_clip_ns == 0ull && st.stage2_hold_ns == 0ull);

    /* Mode 3 overflow-safety: armed deep-clip sample with UINT64_MAX dt_ns escalates cleanly without wraparound. */
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.stage2_clip_armed == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, UINT64_MAX) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_clip_armed == 0u);
}

static void test_gold_shed_mt_release(void)
{
    struct sheng_gold_shed_state st = {0};

    /* 1T CPU-bound 3D game (gpu_busy_pm=450 < 500): enters 0xBF and stays 0xBF even with 3 hot Gold cores. */
    for (int i = 0; i < 20; ++i) {
        assert(sheng_gold_shed_update_ex(&st, 1u, 1, 1, 950u, 0, 0, 3u, 0u, 8000000ull, 450u, 2850u) == SHENG_CPU_MASK_SHED_A710_1);
    }
    assert(st.active == 1u && st.mt_sat_ns == 0ull && st.mt_hold_ns == 0ull);

    /* MT AAA rendering (gpu_busy_pm=650 >= 500, 3 saturated Gold cores): accumulates 40 ms -> releases to 0xFF! */
    for (int i = 0; i < 4; ++i) {
        assert(sheng_gold_shed_update_ex(&st, 1u, 1, 1, 950u, 1, 0, 3u, 0u, 8000000ull, 650u, 2850u) == SHENG_CPU_MASK_SHED_A710_1);
    }
    assert(st.mt_sat_ns == 32000000ull);
    assert(sheng_gold_shed_update_ex(&st, 1u, 1, 1, 950u, 1, 0, 3u, 0u, 8000000ull, 650u, 2850u) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.mt_sat_ns == 0ull && st.mt_hold_ns == 1500000000ull);

    /* Anti-ping-pong hysteresis: spreading 2.84 cores across 4 Gold cores (710 pm each -> d1_hot_cores=0,
     * d1_sum_busy=2840 >= 2000) with gpu_busy=480 >= 450 refreshes 1.5 s hold and stays 0xFF indefinitely. */
    for (int i = 0; i < 100; ++i) {
        assert(sheng_gold_shed_update_ex(&st, 1u, 1, 1, 950u, 1, 0, 0u, 0u, 50000000ull, 480u, 2840u) == SHENG_CPU_MASK_ALL);
        assert(st.mt_hold_ns == 1500000000ull && st.active == 0u);
    }

    /* Leaving MT saturation (low Gold sum 1000 < 2000): decays 1.5 s hold cleanly, then allows 1T 0xBF again. */
    assert(sheng_gold_shed_update_ex(&st, 1u, 1, 1, 950u, 0, 0, 3u, 0u, 1499000000ull, 300u, 1000u) == SHENG_CPU_MASK_ALL);
    assert(st.mt_hold_ns == 1000000ull);
    assert(sheng_gold_shed_update_ex(&st, 1u, 1, 1, 950u, 0, 0, 3u, 0u, 1000000ull, 300u, 1000u) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.mt_hold_ns == 0ull && st.active == 1u);

    /* Manual forced Stage-2 (shed_mode == 2) still obeys explicit user override even under MT saturation. */
    struct sheng_gold_shed_state st2 = {0};
    for (int i = 0; i < 10; ++i) {
        assert(sheng_gold_shed_update_ex(&st2, 2u, 1, 1, 950u, 1, 0, 4u, 0u, 16000000ull, 850u, 3800u) == SHENG_CPU_MASK_SHED_A710_2);
    }

    /* Overflow-safety: UINT64_MAX dt_ns during MT saturation enters mt_hold_ns cleanly without wraparound. */
    struct sheng_gold_shed_state st3 = {0};
    assert(sheng_gold_shed_update_ex(&st3, 1u, 1, 1, 950u, 0, 0, 3u, 0u, UINT64_MAX, 700u, 2800u) == SHENG_CPU_MASK_ALL);
    assert(st3.mt_hold_ns == 1500000000ull && st3.active == 0u);
}

static void test_game_knee_policy(void)
{
    struct sheng_game_knee_state st = {0, 0};

    /* Disabled resets state cleanly and never activates. */
    assert(sheng_game_knee_update(&st, 0, 1, 900u, 500u, 500u) == 0);
    assert(st.active == 0u && st.duty == 0u);

    /* Desktop (!render_framing) or GPU < 800 pm: never engages. */
    for (int i = 0; i < 20; ++i) assert(sheng_game_knee_update(&st, 1, 0, 950u, 500u, 500u) == 0);
    assert(st.active == 0u && st.duty == 0u);
    for (int i = 0; i < 20; ++i) assert(sheng_game_knee_update(&st, 1, 1, 799u, 500u, 500u) == 0);
    assert(st.active == 0u && st.duty == 0u);

    /* P-core saturated or near entry hysteresis (d1 >= 750 or d2 >= 780): NEVER enters even at gpu_busy=950. */
    for (int i = 0; i < 20; ++i) assert(sheng_game_knee_update(&st, 1, 1, 950u, 750u, 600u) == 0);
    for (int i = 0; i < 20; ++i) assert(sheng_game_knee_update(&st, 1, 1, 950u, 600u, 780u) == 0);
    assert(st.active == 0u && st.duty == 0u);

    /* Truly GPU-bound (gpu_busy >= 800, d1 < 750, d2 < 780): engages on tick 5 (duty reaches 10). */
    for (int i = 0; i < 4; ++i) assert(sheng_game_knee_update(&st, 1, 1, 800u, 600u, 650u) == 0);
    assert(sheng_game_knee_update(&st, 1, 1, 800u, 600u, 650u) == 1);
    assert(st.active == 1u && st.duty == 10u);

    /* Saturates at 16 and holds down to gpu_busy >= 720 (even if d1/d2 rise moderately to 820/850 < 880/900). */
    for (int i = 0; i < 4; ++i) assert(sheng_game_knee_update(&st, 1, 1, 880u, 820u, 850u) == 1);
    assert(st.duty == 16u);
    for (int i = 0; i < 5; ++i) assert(sheng_game_knee_update(&st, 1, 1, 720u, 879u, 899u) == 1);
    assert(st.active == 1u && st.duty == 16u);

    /* Drops below 720 while still framing: decays -1/tick and exits at duty <= 3 (13 ticks). */
    for (int i = 0; i < 12; ++i) assert(sheng_game_knee_update(&st, 1, 1, 719u, 600u, 650u) == 1);
    assert(st.duty == 4u);
    assert(sheng_game_knee_update(&st, 1, 1, 719u, 600u, 650u) == 0);
    assert(st.active == 0u && st.duty == 3u);

    /* P-core saturation (d1 >= 880 or d2 >= 900) IMMEDIATELY releases active knee in 1 tick and clears duty! */
    for (int i = 0; i < 5; ++i) (void)sheng_game_knee_update(&st, 1, 1, 900u, 600u, 600u);
    assert(st.active == 1u);
    assert(sheng_game_knee_update(&st, 1, 1, 900u, 880u, 600u) == 0);
    assert(st.active == 0u && st.duty == 0u);
    for (int i = 0; i < 5; ++i) (void)sheng_game_knee_update(&st, 1, 1, 900u, 600u, 600u);
    assert(st.active == 1u);
    assert(sheng_game_knee_update(&st, 1, 1, 900u, 600u, 900u) == 0);
    assert(st.active == 0u && st.duty == 0u);

    /* Leaving game (!render_framing) decays faster (-2/tick) to exit cleanly. */
    for (int i = 0; i < 6; ++i) (void)sheng_game_knee_update(&st, 1, 1, 900u, 600u, 600u);
    assert(st.active == 1u && st.duty == 12u);
    for (int i = 0; i < 4; ++i) assert(sheng_game_knee_update(&st, 1, 0, 900u, 600u, 600u) == 1);
    assert(st.duty == 4u);
    assert(sheng_game_knee_update(&st, 1, 0, 900u, 600u, 600u) == 0);
    assert(st.active == 0u && st.duty == 2u);

    /* Rollback disabled clears active latch immediately. */
    for (int i = 0; i < 5; ++i) (void)sheng_game_knee_update(&st, 1, 1, 900u, 600u, 600u);
    assert(st.active == 1u);
    assert(sheng_game_knee_update(&st, 0, 1, 900u, 600u, 600u) == 0);
    assert(st.active == 0u && st.duty == 0u);

    /* Raised domain V/F efficiency-knee floors: d2 >= 2323.2 MHz, d1 >= 1920.0 MHz, d0 untouched. */
    assert(sheng_game_knee_cap_khz(2u, 2956800u, 75000, 75000, 0, 1) == 2956800u);
    assert(sheng_game_knee_cap_khz(2u, 2956800u, 75000, 75000, 1, 0) == 2956800u);
    assert(sheng_game_knee_cap_khz(0u, 2016000u, 95000, 95000, 1, 1) == 2016000u);
    assert(sheng_game_knee_cap_khz(2u, 2956800u, THERMAL_NONE, THERMAL_NONE, 1, 1) == 2515200u);
    assert(sheng_game_knee_cap_khz(2u, 2956800u, 87999, 91999, 1, 1) == 2515200u);
    assert(sheng_game_knee_cap_khz(2u, 2956800u, 88000, 80000, 1, 1) == 2323200u);
    assert(sheng_game_knee_cap_khz(2u, 2956800u, 80000, 92000, 1, 1) == 2323200u); /* p_hot - 4 C = 88 C */
    assert(sheng_game_knee_cap_khz(2u, 2956800u, 96000, 96000, 1, 1) == 2323200u); /* strict floor >= 2323.2 MHz */
    assert(sheng_game_knee_cap_khz(1u, 2803200u, 87999, 91999, 1, 1) == 2054400u);
    assert(sheng_game_knee_cap_khz(1u, 2803200u, 88000, 80000, 1, 1) == 1920000u);
    assert(sheng_game_knee_cap_khz(1u, 2803200u, 96000, 96000, 1, 1) == 1920000u); /* strict floor >= 1920.0 MHz */

    /* Raised L3 knee floor: 0 uncapped when disabled/inactive, 1651.2 MHz < 86 C, 1536.0 MHz >= 86 C. */
    assert(sheng_game_knee_l3_cap_khz(75000, 0, 1) == 0u);
    assert(sheng_game_knee_l3_cap_khz(75000, 1, 0) == 0u);
    assert(sheng_game_knee_l3_cap_khz(THERMAL_NONE, 1, 1) == 1651200u);
    assert(sheng_game_knee_l3_cap_khz(85999, 1, 1) == 1651200u);
    assert(sheng_game_knee_l3_cap_khz(86000, 1, 1) == 1536000u);
    assert(sheng_game_knee_l3_cap_khz(96000, 1, 1) == 1536000u);

    /* GPU-bound gaming caps CPU mem_bcm to tier 1; disabled/inactive or already <= 1 keeps policy max. */
    assert(sheng_game_knee_mem_bcm_max_tier(0, 1, 2u) == 2u);
    assert(sheng_game_knee_mem_bcm_max_tier(1, 0, 2u) == 2u);
    assert(sheng_game_knee_mem_bcm_max_tier(1, 1, 2u) == 1u);
    assert(sheng_game_knee_mem_bcm_max_tier(1, 1, 1u) == 1u);
    assert(sheng_game_knee_mem_bcm_max_tier(1, 1, 0u) == 0u);
}

static void test_battery_thermal_bypass_policy(void)
{
    uint8_t active = 0u;

    /* Manual user charge limit always wins and clears automatic bypass state. */
    active = 1u;
    assert(sheng_battery_thermal_bypass_update(&active, 1, 85u, 1, 95, 82000) == 85u);
    assert(active == 0u);

    /* Disabled, on battery, invalid SoC, or missing thermal reading stays off. */
    assert(sheng_battery_thermal_bypass_update(&active, 0, 0u, 1, 95, 82000) == 0u && active == 0u);
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 0, 95, 82000) == 0u && active == 0u);
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, -1, 82000) == 0u && active == 0u);
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 95, THERMAL_NONE) == 0u && active == 0u);

    /* Below entry thresholds (SoC < 60% or desktop fast-charge temp < 80 C): stays off. */
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 59, 85000) == 0u && active == 0u);
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 85, 79999) == 0u && active == 0u);

    /* Entry at SoC >= 60% and temp >= 80 C returns constant 60% bypass limit. */
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 60, 80000) == 60u && active == 1u);

    /* Hysteresis holds in 70..79.9 C and SoC 58..59%. */
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 58, 70000) == 60u && active == 1u);
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 100, 75000) == 60u && active == 1u);

    /* Exits when temp drops below 70 C. */
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 75, 69999) == 0u && active == 0u);

    /* Re-enters and exits cleanly when SoC drops below 58% or AC disconnects. */
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 75, 82000) == 60u && active == 1u);
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 57, 82000) == 0u && active == 0u);
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 1, 75, 82000) == 60u && active == 1u);
    assert(sheng_battery_thermal_bypass_update(&active, 1, 0u, 0, 75, 82000) == 0u && active == 0u);

    /* Gated step policy: cool battery (32 C) blocks transient SoC >= 80 C spikes; warm battery (>= 40 C) requires 30 s sustain. */
    ShengBatteryThermalBypass st = {0};
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 85000, 32000, 0) == 0u && !st.active && !st.hot_pending);
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 85000, 32000, 60000) == 0u && !st.active && !st.hot_pending);
    /* Warm battery >= 40 C starts sustain timer but does not trigger until 30 s continuous. */
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 82000, 40000, 100000) == 0u && !st.active && st.hot_pending);
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 82000, 40000, 129999) == 0u && !st.active && st.hot_pending);
    /* Dip below 80 C resets sustain timer. */
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 79999, 40000, 130000) == 0u && !st.active && !st.hot_pending);
    /* Full 30 s sustain with battery >= 40 C activates 60% bypass. */
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 82000, 41000, 200000) == 0u && !st.active && st.hot_pending);
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 82000, 41000, 230000) == 60u && st.active);
    /* Hysteresis holds while battery >= 36 C, SoC >= 58%, SoC temp >= 70 C. */
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 58, 70000, 36000, 240000) == 60u && st.active);
    /* Exits when battery cools below 36 C. */
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 82000, 35999, 250000) == 0u && !st.active);
    /* Unknown battery temp (THERMAL_NONE) still requires 30 s sustained SoC >= 80 C. */
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 82000, THERMAL_NONE, 300000) == 0u && !st.active && st.hot_pending);
    assert(sheng_battery_thermal_bypass_step(&st, 1, 0u, 1, 65, 82000, THERMAL_NONE, 330000) == 60u && st.active);
    /* Manual limit overrides and clears state. */
    assert(sheng_battery_thermal_bypass_step(&st, 1, 80u, 1, 65, 82000, 42000, 340000) == 80u && !st.active && !st.hot_pending);
}

static void test_anti_lmh_soft_cap(void)
{
    /* Disabled, non-framing, 1T Minecraft (gpu_busy_pm < 500), unknown temp, or cool (< 86 C): uncapped. */
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 95000, 0, 1, 700u) == 2956800u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 95000, 1, 0, 700u) == 2956800u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 95000, 1, 1, 499u) == 2956800u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, THERMAL_NONE, 1, 1, 700u) == 2956800u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 85999, 1, 1, 700u) == 2956800u);
    assert(sheng_anti_lmh_cap_khz(1u, 2803200u, 85999, 1, 1, 700u) == 2803200u);

    /* d0 (A510) is always untouched by VDD_APC1 anti-LMh soft cap. */
    assert(sheng_anti_lmh_cap_khz(0u, 2016000u, 95000, 1, 1, 900u) == 2016000u);

    /* d2 (X3) smooth 3-step ladder: 86..89.9 C -> 2515.2, 90..93.9 C -> 2323.2, >= 94 C -> 2092.8 MHz. */
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 86000, 1, 1, 500u) == 2515200u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 89999, 1, 1, 900u) == 2515200u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 90000, 1, 1, 500u) == 2323200u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 93999, 1, 1, 900u) == 2323200u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 94000, 1, 1, 500u) == 2092800u);
    assert(sheng_anti_lmh_cap_khz(2u, 2956800u, 98000, 1, 1, 900u) == 2092800u);

    /* d1 (4xGold) smooth 3-step ladder: 86..89.9 C -> 2188.8, 90..93.9 C -> 2054.4, >= 94 C -> 1920.0 MHz. */
    assert(sheng_anti_lmh_cap_khz(1u, 2803200u, 86000, 1, 1, 500u) == 2188800u);
    assert(sheng_anti_lmh_cap_khz(1u, 2803200u, 89999, 1, 1, 900u) == 2188800u);
    assert(sheng_anti_lmh_cap_khz(1u, 2803200u, 90000, 1, 1, 500u) == 2054400u);
    assert(sheng_anti_lmh_cap_khz(1u, 2803200u, 93999, 1, 1, 900u) == 2054400u);
    assert(sheng_anti_lmh_cap_khz(1u, 2803200u, 94000, 1, 1, 500u) == 1920000u);
    assert(sheng_anti_lmh_cap_khz(1u, 2803200u, 98000, 1, 1, 900u) == 1920000u);

    /* Never raises a lower non_turbo_max_khz (e.g. small test LUT). */
    assert(sheng_anti_lmh_cap_khz(2u, 2400000u, 95000, 1, 1, 800u) == 2400000u);
    assert(sheng_anti_lmh_cap_khz(1u, 1800000u, 95000, 1, 1, 800u) == 1800000u);
}

static void test_mem_bcm_effective_max_tier(void)
{
    struct sheng_mem_bcm_cap_state st = {0};

    /* Disabled or policy_max_tier <= 1: preserve policy_max_tier verbatim. */
    assert(sheng_mem_bcm_effective_max_tier(&st, 0, 1, 900u, 0, 95000, 1, 2u, 2u) == 2u);
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 900u, 0, 95000, 1, 2u, 1u) == 1u);
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 900u, 0, 95000, 1, 2u, 0u) == 0u);

    /* Pure CPU (!render_framing) or low-GPU 3D (< 500 pm): keep tier 2 even when hot. */
    st.hot_latch = 0u;
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 0, 900u, 0, 92000, 1, 2u, 2u) == 2u);
    assert(st.hot_latch == 1u);
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 499u, 0, 92000, 1, 2u, 2u) == 2u);

    /* Cold heavy 3D burst (< 88 C, !mem_thermal, tl < 2, !game_knee): keep tier 2. */
    st.hot_latch = 0u;
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 850u, 0, 87999, 0, 1u, 2u) == 2u);
    assert(st.hot_latch == 0u);

    /* Hot heavy 3D (>= 88 C): caps to tier 1 even when game_knee == 0 (CPU saturated). */
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 850u, 0, 88000, 0, 1u, 2u) == 1u);
    assert(st.hot_latch == 1u);

    /* Hysteresis holds in 84..87.9 C and releases cleanly below 84 C. */
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 500u, 0, 84000, 0, 0u, 2u) == 1u);
    assert(st.hot_latch == 1u);
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 500u, 0, 83999, 0, 0u, 2u) == 2u);
    assert(st.hot_latch == 0u);

    /* DDR mem-thermal or live_therm_level >= 2 during heavy 3D caps to tier 1 immediately. */
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 600u, 0, 75000, 1, 0u, 2u) == 1u);
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 600u, 0, 75000, 0, 2u, 2u) == 1u);

    /* game_knee_active alone continues to cap to tier 1. */
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 820u, 1, 70000, 0, 0u, 2u) == 1u);

    /* Missing temp clears hot_latch cleanly. */
    st.hot_latch = 1u;
    assert(sheng_mem_bcm_effective_max_tier(&st, 1, 1, 820u, 0, THERMAL_NONE, 0, 0u, 2u) == 2u);
    assert(st.hot_latch == 0u);
}

int main(void)
{
    test_cpu_thermal_caps();
    test_render_workload_policy();
    test_d0_framing_cap();
    test_d1_lmh_cap();
    test_gold_shed_policy();
    test_gold_shed_mt_release();
    test_game_knee_policy();
    test_anti_lmh_soft_cap();
    test_mem_bcm_effective_max_tier();
    test_battery_thermal_bypass_policy();
    test_gpu_thermal_and_dcvs();
    test_snapshot_freshness();
    printf("PASS: thermal_policy_host (CPU E-first shedding, ACK P curves, gold shed + MT release, game knee, anti-LMh soft cap, mem_bcm cap, DDR hyst, GPU DCVS & thermal ceiling)\n");
    return 0;
}
