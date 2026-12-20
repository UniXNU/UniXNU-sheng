// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SM8550 GPU DCVS policy (package/GpuDcvsPolicy.h).
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "../GpuDcvsPolicy.h"

namespace {
int gFails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++gFails; \
    } \
} while (0)

ShengGpuDcvsInput baseInput(unsigned cur) {
    ShengGpuDcvsInput in = {};
    in.cur = cur;
    in.hold = 0;
    in.span_active = 1;
    in.active = true;
    in.busy_active = true;
    in.sum_busy = 1600000ull;   // 10% busy in 16 ms
    in.sum_ns = 16000000ull;
    in.need_mhz = 100ull;
    in.peak_mhz = 100ull;
    in.run_ns = 0;
    in.quiet_ns = 0;
    in.disp_age_ns = UINT64_MAX;
    in.touch_active = false;
    in.wake_active = false;
    in.gpu_mc = 65000;          // 65 C nominal
    return in;
}

void testConfigClamps() {
    auto c = sheng_gpu_dcvs_make_config(3, 6, 400, true, 90, 5);
    CHECK(c.floor == 3 && c.active_floor == 6 && c.idle_ns == 400000000ull);
    CHECK(c.max_mc == 90000 && c.hyst_mc == 5000 && c.display_wake);

    auto cLow = sheng_gpu_dcvs_make_config(0, 1, 10, false, 40, 1);
    CHECK(cLow.floor == 1 && cLow.active_floor == 1 && cLow.idle_ns == 80000000ull);
    CHECK(cLow.max_mc == 70000 && cLow.hyst_mc == 2000 && !cLow.display_wake);

    auto cHigh = sheng_gpu_dcvs_make_config(99, 99, 99999, true, 200, 99);
    CHECK(cHigh.floor == SHENG_GPU_TOP && cHigh.active_floor == SHENG_GPU_TOP && cHigh.idle_ns == 5000000000ull);
    CHECK(cHigh.max_mc == 105000 && cHigh.hyst_mc == 5000);
}

void testImmediateTopAndStepRamp() {
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 90, 5);
    ShengGpuDcvsState st = {};

    // 85% busy jumps immediately from L3 -> L8 (680 MHz)
    auto in = baseInput(3);
    in.sum_busy = 13600000ull; // 85%
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == SHENG_GPU_TOP && d.reason == 1 && !d.display_boosted);

    // 45% busy scales smoothly by 1.1x need_mhz (not jumping straight to L8)
    in = baseInput(3);
    in.sum_busy = 7200000ull; // 45%
    in.need_mhz = 350ull;     // 350 * 1.1 = 385 -> L4 (401 MHz)
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 4 && d.reason == 2);

    // 25% busy with low need_mhz does NOT apply an artificial +2 jump; obeys active_floor=6
    in = baseInput(3);
    in.sum_busy = 4000000ull; // 25%
    in.need_mhz = 200ull;     // 200 * 1.1 = 220 -> L1 (< cur)
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 6 && d.reason == 7);

    // High need_mhz caps at L8
    in = baseInput(7);
    in.need_mhz = 700ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == SHENG_GPU_TOP && d.reason == 2);
}

void testDisplayBoundBoostAndExpiry() {
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 90, 5);
    ShengGpuDcvsState st = {};

    // Display fence wait 50 ms ago + active GPU at 10% busy -> instant L8 with display_boosted
    auto in = baseInput(3);
    in.disp_age_ns = 50000000ull;
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == SHENG_GPU_TOP && d.reason == 1 && d.display_boosted);

    // Expired display wait (251 ms) does NOT boost to L8; raises to active_floor L6 instead
    in = baseInput(3);
    in.disp_age_ns = 251000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 6 && d.reason == 7 && !d.display_boosted);

    // Disabled display_wake ignores fresh display wait
    const auto cfgOff = sheng_gpu_dcvs_make_config(3, 6, 400, false, 90, 5);
    in = baseInput(3);
    in.disp_age_ns = 10000000ull;
    d = sheng_gpu_dcvs_decide(&cfgOff, &in, &st);
    CHECK(d.want == 6 && d.reason == 7 && !d.display_boosted);

    // Inactive GPU does NOT trigger display_bound even with fresh wait
    in = baseInput(3);
    in.active = false;
    in.busy_active = false;
    in.span_active = 0;
    in.sum_busy = 0;
    in.disp_age_ns = 5000000ull;
    in.quiet_ns = 100000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 3 && !d.display_boosted && !d.rested);
}

void testActiveFloorAndAntiSawtoothHysteresis() {
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 90, 5);
    ShengGpuDcvsState st = {};

    // Starting at L8 with light active load (10% busy): requires 4 + hold windows to step down L8->L7
    auto in = baseInput(8);
    in.hold = 1; // just stepped up -> needs 5 windows
    for (unsigned i = 0; i < 4; ++i) {
        auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
        CHECK(d.want == 8);
    }
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 7 && d.reason == 3);

    // Once at active_floor L6 while busy_active, never steps down below L6
    st = {};
    in = baseInput(6);
    for (unsigned i = 0; i < 20; ++i) {
        d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
        CHECK(d.want == 6);
    }

    // Brief 350 ms CPU stall (idle GPU) does NOT drop to L3; >= 400 ms drops cleanly and sets rested
    st = {};
    in = baseInput(8);
    in.span_active = 0;
    in.active = false;
    in.busy_active = false;
    in.sum_busy = 0;
    in.quiet_ns = 350000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.rested);

    in.quiet_ns = 400000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 3 && d.reason == 4 && d.rested);
}

void testThermalHeadroomAndCoolingHysteresis() {
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 95, 5); // 90..95 C band
    ShengGpuDcvsState st = {};
    auto in = baseInput(8);
    in.sum_busy = 14000000ull; // 87.5% busy -> wants L8

    // 88.8 C (steady-state gaming) and 90.0 C: full 680 MHz (L8), not warm_capped
    in.gpu_mc = 88800;
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.warm_capped && !d.cooling_sample && !st.cooling);
    in.gpu_mc = 90000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.warm_capped && !d.cooling_sample && !st.cooling);

    // 90.6 C: rounded headroom keeps full 680 MHz (L8), no premature drop right above 90 C
    in.gpu_mc = 90600;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.warm_capped && !st.cooling);

    // Warm band eases across 4 steps down to warm_floor = L4 (401 MHz), avoiding steep mid-band drops
    const struct { int32_t mc; unsigned expect; } ladder[] = {
        {91000, 7}, {92000, 6}, {93200, 5}, {94600, 4},
    };
    for (const auto &pt : ladder) {
        in.gpu_mc = pt.mc;
        d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
        CHECK(d.want == pt.expect && d.warm_capped && !d.cooling_sample && !st.cooling);
    }
    // 1 C hysteresis holds L4 at 94.0 C (no jitter at boundary), then relaxes cleanly once >= 1 C below
    in.gpu_mc = 94000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 4 && d.warm_capped && !d.cooling_sample && !st.cooling);
    in.gpu_mc = 92800;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 6 && d.warm_capped && !d.cooling_sample && !st.cooling);
    // 95.0 C enters cooling latch -> floor L3
    in.gpu_mc = 95000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 3 && d.cooling_sample && st.cooling);
    CHECK(!sheng_gpu_dcvs_eligible(&cfg, st.cooling, in.gpu_mc, 3));

    // Cooling latch holds at 91.0 C (above 90 C resume)
    in.gpu_mc = 91000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 3 && d.cooling_sample && st.cooling);

    // Exits cooling cleanly at <= 90.0 C -> back to L8
    in.gpu_mc = 90000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.cooling_sample && !d.warm_capped && !st.cooling);

    // THERMAL_NONE clears cooling safely without UB
    st.cooling = true;
    in.gpu_mc = SHENG_GPU_THERMAL_NONE;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !st.cooling && !d.cooling_sample && !d.warm_capped);
    CHECK(sheng_gpu_dcvs_eligible(&cfg, st.cooling, SHENG_GPU_THERMAL_NONE, 3));
    CHECK(!sheng_gpu_dcvs_eligible(&cfg, st.cooling, SHENG_GPU_THERMAL_NONE, 8));

    // Runtime effective config (thermal_floor=1): warm band still floors at L4, hard cooldown drops to L1
    auto cfgLowFloor = cfg;
    cfgLowFloor.thermal_floor = 1;
    st = {};
    in.gpu_mc = 94600;
    d = sheng_gpu_dcvs_decide(&cfgLowFloor, &in, &st);
    CHECK(d.want == 4 && d.warm_capped && !d.cooling_sample && !st.cooling);
    in.gpu_mc = 95000;
    d = sheng_gpu_dcvs_decide(&cfgLowFloor, &in, &st);
    CHECK(d.want == 1 && d.cooling_sample && st.cooling);
}

void testBrightSaveDesktopFloor() {
    const auto base = sheng_gpu_dcvs_make_config(3, 6, 400, true, 95, 5);
    auto cfg = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, false);
    CHECK(cfg.floor == 3 && cfg.active_floor == 6 && cfg.allow_boost);
    sheng_gpu_dcvs_apply_bright_save(&cfg, SHENG_GPU_PM_AUTO, false, false, true);
    CHECK(cfg.floor == 1 && cfg.thermal_floor == 1 && cfg.active_floor == 6 && cfg.allow_boost);

    // Active GPU render (gaming) preserves floor=3 intact.
    auto gameCfg = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, true);
    sheng_gpu_dcvs_apply_bright_save(&gameCfg, SHENG_GPU_PM_AUTO, false, true, true);
    CHECK(gameCfg.floor == 3 && gameCfg.active_floor == 6);

    // bright_save=false keeps legacy floor=3.
    auto offCfg = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, false);
    sheng_gpu_dcvs_apply_bright_save(&offCfg, SHENG_GPU_PM_AUTO, false, false, false);
    CHECK(offCfg.floor == 3);
}
} // namespace

int main() {
    testConfigClamps();
    testImmediateTopAndStepRamp();
    testDisplayBoundBoostAndExpiry();
    testActiveFloorAndAntiSawtoothHysteresis();
    testThermalHeadroomAndCoolingHysteresis();
    testBrightSaveDesktopFloor();
    if (gFails) {
        std::fprintf(stderr, "gpu_dcvs_policy_host: %d failures\n", gFails);
        return 1;
    }
    std::printf("PASS: gpu_dcvs_policy_host (all scenarios)\n");
    return 0;
}
