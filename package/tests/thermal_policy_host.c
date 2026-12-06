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

    /* E-cluster sheds first at P >= 80/85/90/95 C or when P LMh is active, freeing headroom for Gold/Prime. */
    assert(sheng_thermal_domain_cap_pct(0, 65000, 80000, 0, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 75000, 0, 1, 1, 0) == 55u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 85000, 0, 0, 1, 0) == 55u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 90000, 0, 0, 1, 0) == 50u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 95000, 0, 0, 1, 0) == 45u);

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

    /* Round-4 Prime-protecting cooperative d1 shedding & d0 floor under d2 LMh:
     * - Inactive when disabled, not framing, or Prime busy < 700.
     * - Step 1 (d1 LMh or p_hot >= 85 C): d1 capped to 83% (~2326 MHz), d2 untouched.
     * - Step 2 (d2 LMh): d1 capped to 75% (~2102 MHz, >= 1804.8 MHz floor), d0 shed to e_floor_khz (>= 768 MHz), d2 untouched.
     * - PR #171 SLEEPING (50% = 1401.6 MHz) still wins via min() over cooperative d1 cap. */
    assert(sheng_thermal_prime_shed_cap_khz(1, 2803200, 768000, 95000, 1, 900, 1, 1, 0) == 2803200u);
    assert(sheng_thermal_prime_shed_cap_khz(1, 2803200, 768000, 95000, 0, 900, 1, 1, 1) == 2803200u);
    assert(sheng_thermal_prime_shed_cap_khz(1, 2803200, 768000, 95000, 1, 699, 1, 1, 1) == 2803200u);
    assert(sheng_thermal_prime_shed_cap_khz(1, 2803200, 768000, 84000, 1, 900, 0, 0, 1) == 2803200u);
    assert(sheng_thermal_prime_shed_cap_khz(1, 2803200, 768000, 85000, 1, 900, 0, 0, 1) == 2326656u);
    assert(sheng_thermal_prime_shed_cap_khz(1, 2803200, 768000, 75000, 1, 900, 1, 0, 1) == 2326656u);
    assert(sheng_thermal_prime_shed_cap_khz(1, 2803200, 768000, 75000, 1, 900, 0, 1, 1) == 2102400u);
    assert(sheng_thermal_prime_shed_cap_khz(0, 2016000, 768000, 95000, 1, 900, 1, 0, 1) == 2016000u);
    assert(sheng_thermal_prime_shed_cap_khz(0, 2016000, 768000, 95000, 1, 900, 0, 1, 1) == 768000u);
    assert(sheng_thermal_prime_shed_cap_khz(2, 2956800, 768000, 95000, 1, 1000, 1, 1, 1) == 2956800u);
    /* PR #171 SLEEPING beats cooperative d1 shed via min(). */
    const uint32_t sleep_d1 = sheng_thermal_domain_cap_khz(1, 2803200, 768000, 80000, 80000, 4, 1, 1, 0);
    const uint32_t shed_d1 = sheng_thermal_prime_shed_cap_khz(1, 2803200, 768000, 80000, 1, 950, 1, 1, 1);
    assert(sleep_d1 == 1401600u && sleep_d1 < shed_d1);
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

    /* GPU-bound 3K (> 75% busy) jumps to 680 MHz immediately in 1 window. */
    struct sheng_gpu_dcvs_decision d_sat = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 4, 3, 4, 8, 0, 0, 12500000ull, 16000000ull, 0, 625, 625, 0, 1, 1, 0, 0, 0);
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

int main(void)
{
    test_cpu_thermal_caps();
    test_gpu_thermal_and_dcvs();
    test_snapshot_freshness();
    printf("PASS: thermal_policy_host (CPU E-first shedding, ACK P curves, DDR hyst, GPU DCVS & thermal ceiling)\n");
    return 0;
}
